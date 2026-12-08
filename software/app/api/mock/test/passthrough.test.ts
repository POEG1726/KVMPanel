import { describe, expect, it } from 'vitest';
import type { FastifyInstance } from 'fastify';
import { buildServer } from '../src/server.js';
import { check, login, userWith } from './helpers.js';
import { releasePlan, hidInstances, type PtInterface } from '../src/routes/passthrough.js';

const SERVER = '127.0.0.1:3240';
const IDLE = { state: 'idle', server: null, busid: null, device: null, plan: null, error: null };

async function cookie() {
  const app = await buildServer();
  return { app, cookie: await login(app) };
}

/** list + probe so the session sits in ready. */
async function probe(app: FastifyInstance, ck: string) {
  const list = await app.inject({ method: 'POST', url: '/api/usb/passthrough/devices', headers: { cookie: ck }, payload: { server: SERVER } });
  expect(list.statusCode).toBe(200);
  const probeRes = await app.inject({ method: 'POST', url: '/api/usb/passthrough/probe', headers: { cookie: ck }, payload: { server: SERVER, busid: '1-1' } });
  expect(probeRes.statusCode).toBe(200);
  return probeRes;
}

describe('usb passthrough (design 5.5, Task 8 contract)', () => {
  it('starts idle with every status field present as null', async () => {
    const { app, cookie: ck } = await cookie();
    const res = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    expect(res.statusCode).toBe(200);
    check('getUsbPassthrough', res);
    expect(res.json()).toEqual(IDLE);
  });

  it('requires the usb permission', async () => {
    const { app } = await cookie();
    const res = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: await userWith(app, ['panel']) } });
    expect(res.statusCode).toBe(403);
    check('getUsbPassthrough', res);
  });

  it('lists the fake YubiKey with its three interfaces', async () => {
    const { app, cookie: ck } = await cookie();
    const res = await app.inject({ method: 'POST', url: '/api/usb/passthrough/devices', headers: { cookie: ck }, payload: { server: SERVER } });
    expect(res.statusCode).toBe(200);
    check('listPassthroughDevices', res);
    expect(res.json().devices).toEqual([
      {
        path: 'usb1/1-1', busid: '1-1', busnum: 1, devnum: 7, speed: 2,
        id_vendor: 0x1050, id_product: 0x0407, bcd_device: 0x5405,
        class: 0, subclass: 0, protocol: 0, configuration_value: 1, num_configurations: 1, num_interfaces: 3,
        interfaces: [[3, 1, 1], [3, 0, 0], [11, 0, 0]],
      },
    ]);
  });

  it('rejects an invalid server address like the backend does', async () => {
    const { app, cookie: ck } = await cookie();
    for (const server of ['localhost', 'localhost:0', 'localhost:70000', ':3240', '[:::]:3240', `${'a'.repeat(260)}:3240`]) {
      const res = await app.inject({ method: 'POST', url: '/api/usb/passthrough/devices', headers: { cookie: ck }, payload: { server } });
      expect(res.statusCode).toBe(400);
      check('listPassthroughDevices', res);
      expect(res.json()).toEqual({ error: 'invalid_server' });
    }
    // A real bracketed IPv6 host is fine, matching Ipv6Addr::parse.
    const v6 = await app.inject({ method: 'POST', url: '/api/usb/passthrough/devices', headers: { cookie: ck }, payload: { server: '[::1]:3240' } });
    expect(v6.statusCode).toBe(200);
    check('listPassthroughDevices', v6);
    const busid = await app.inject({ method: 'POST', url: '/api/usb/passthrough/probe', headers: { cookie: ck }, payload: { server: SERVER, busid: 'no spaces' } });
    expect(busid.statusCode).toBe(400);
    check('probePassthroughDevice', busid);
    expect(busid.json()).toEqual({ error: 'invalid_busid' });
    // A busid the server does not export fails like a proxy attach failure, and leaves idle with the reason.
    const ghost = await app.inject({ method: 'POST', url: '/api/usb/passthrough/probe', headers: { cookie: ck }, payload: { server: SERVER, busid: '9-9' } });
    expect(ghost.statusCode).toBe(502);
    check('probePassthroughDevice', ghost);
    expect(ghost.json()).toEqual({ error: 'passthrough_unreachable', detail: { reason: 'proxy_spawn' } });
    const after = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    expect(after.json()).toEqual({ ...IDLE, error: 'proxy_spawn' });
  });

  it('reports an unreachable server with 502 passthrough_unreachable', async () => {
    const { app, cookie: ck } = await cookie();
    const res = await app.inject({ method: 'POST', url: '/api/usb/passthrough/devices', headers: { cookie: ck }, payload: { server: 'key.invalid:3240' } });
    expect(res.statusCode).toBe(502);
    check('listPassthroughDevices', res);
    expect(res.json()).toEqual({ error: 'passthrough_unreachable', detail: { reason: 'proxy_timeout' } });
  });

  it('classifies interfaces on probe and moves the session to ready', async () => {
    const { app, cookie: ck } = await cookie();
    const res = await probe(app, ck);
    check('probePassthroughDevice', res);
    expect(res.json()).toEqual({
      vendor: 0x1050, product: 0x0407, speed: 'full',
      interfaces: [
        { number: 0, class: 3, subclass: 1, protocol: 1, backend: null, reason: 'boot_keyboard_or_mouse', in: 0, out: 0 },
        { number: 1, class: 3, subclass: 0, protocol: 0, backend: 'hid', reason: null, in: 1, out: 1 },
        { number: 2, class: 11, subclass: 0, protocol: 0, backend: null, reason: 'smart_card', in: 1, out: 1 },
      ],
    });
    const status = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    check('getUsbPassthrough', status);
    expect(status.json().state).toBe('ready');
    expect(status.json().busid).toBe('1-1');
    expect(status.json().server).toBe(SERVER);
  });

  it('dry-run releases the microphone for the FIDO interface and emits a status event', async () => {
    const { app, cookie: ck } = await cookie();
    await probe(app, ck);
    let events = 0;
    app.kvm.events.on('usb_passthrough', () => (events += 1));
    const res = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [1], dry_run: true } });
    expect(res.statusCode).toBe(200);
    check('connectPassthroughDevice', res);
    expect(res.json()).toEqual({ plan: { released: ['microphone'], in: 5, out: 2 } });
    expect(events).toBe(1);
    const status = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    expect(status.json().state).toBe('ready');
    expect(status.json().plan).toEqual({ released: ['microphone'], in: 5, out: 2 });
  });

  it('refuses a rejected interface and connect before probe', async () => {
    const { app, cookie: ck } = await cookie();
    const early = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [1], dry_run: true } });
    expect(early.statusCode).toBe(409);
    check('connectPassthroughDevice', early);
    expect(early.json()).toEqual({ error: 'passthrough_not_ready' });
    await probe(app, ck);
    const rejected = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [0], dry_run: true } });
    expect(rejected.statusCode).toBe(400);
    check('connectPassthroughDevice', rejected);
    expect(rejected.json()).toEqual({ error: 'unsupported_interface' });
    const unknown = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [7], dry_run: true } });
    expect(unknown.statusCode).toBe(400);
    check('connectPassthroughDevice', unknown);
    expect(unknown.json()).toEqual({ error: 'invalid_interfaces' });
    const shape = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [1, 1], dry_run: true } });
    expect(shape.statusCode).toBe(400);
    expect(shape.json()).toEqual({ error: 'invalid_interfaces' });
    const dry = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [1], dry_run: 'yes' } });
    expect(dry.statusCode).toBe(400);
    expect(dry.json()).toEqual({ error: 'invalid_dry_run' });
  });

  it('refuses apply while ready and permits it after cancelling', async () => {
    const { app, cookie: ck } = await cookie();
    await probe(app, ck);
    const refused = await app.inject({ method: 'POST', url: '/api/usb/apply', headers: { cookie: ck } });
    expect(refused.statusCode).toBe(409);
    check('applyUsb', refused);
    expect(refused.json()).toEqual({ error: 'passthrough_active' });
    const cancel = await app.inject({ method: 'POST', url: '/api/usb/passthrough/disconnect', headers: { cookie: ck } });
    expect(cancel.statusCode).toBe(200);
    check('disconnectPassthroughDevice', cancel);
    const apply = await app.inject({ method: 'POST', url: '/api/usb/apply', headers: { cookie: ck } });
    expect(apply.statusCode).toBe(202);
    check('applyUsb', apply);
  });

  it('connect activates the session, apply is refused, disconnect restores idle', async () => {
    const { app, cookie: ck } = await cookie();
    await probe(app, ck);
    let passthroughEvents = 0;
    let reenumerated = 0;
    app.kvm.events.on('usb_passthrough', () => (passthroughEvents += 1));
    app.kvm.events.on('usb_reenumerated', () => (reenumerated += 1));

    const connect = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [1], dry_run: false } });
    expect(connect.statusCode).toBe(200);
    check('connectPassthroughDevice', connect);
    expect(connect.json()).toEqual({ plan: { released: ['microphone'], in: 5, out: 2 } });

    const status = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    check('getUsbPassthrough', status);
    expect(status.json().state).toBe('active');

    // The USB functions page keeps showing the normal set: applied is untouched and pending is false.
    const applied = await app.inject({ method: 'GET', url: '/api/usb/applied', headers: { cookie: ck } });
    expect(applied.json().usb.microphone).toBe(true);
    expect(applied.json().pending).toBe(false);

    const apply = await app.inject({ method: 'POST', url: '/api/usb/apply', headers: { cookie: ck } });
    expect(apply.statusCode).toBe(409);
    check('applyUsb', apply);
    expect(apply.json()).toEqual({ error: 'passthrough_active' });

    const again = await app.inject({ method: 'POST', url: '/api/usb/passthrough/connect', headers: { cookie: ck }, payload: { interfaces: [1], dry_run: true } });
    expect(again.statusCode).toBe(409);
    expect(again.json()).toEqual({ error: 'passthrough_active' });

    const disconnect = await app.inject({ method: 'POST', url: '/api/usb/passthrough/disconnect', headers: { cookie: ck } });
    expect(disconnect.statusCode).toBe(200);
    check('disconnectPassthroughDevice', disconnect);
    expect(disconnect.json()).toEqual({ state: 'idle' });
    expect(passthroughEvents).toBeGreaterThanOrEqual(2);
    expect(reenumerated).toBe(2);

    const idle = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    expect(idle.json()).toEqual(IDLE);
  });

  it('disconnect is idempotent when idle', async () => {
    const { app, cookie: ck } = await cookie();
    const res = await app.inject({ method: 'POST', url: '/api/usb/passthrough/disconnect', headers: { cookie: ck } });
    expect(res.statusCode).toBe(200);
    check('disconnectPassthroughDevice', res);
    expect(res.json()).toEqual({ state: 'idle' });
    const idle = await app.inject({ method: 'GET', url: '/api/usb/passthrough', headers: { cookie: ck } });
    expect(idle.json()).toEqual(IDLE);
  });
});

describe('releasePlan FFS fallback (Task 8 select_plan)', () => {
  const HID = (number: number): PtInterface => ({ number, class: 3, subclass: 0, protocol: 0, backend: 'hid', reason: null, in: 1, out: 1 });
  const APPLIED = {
    keyboard: true, mouse_rel: true, mouse_abs: false, mouse_merge: false, storage: true, microphone: false,
    net: false, net_mode: 'ncm' as const, acm: false, telemetry: true, companion: false,
  };

  it('counts the applied HID instances', () => {
    expect(hidInstances(APPLIED)).toBe(3); // keyboard + relative mouse + standalone telemetry
  });

  it('switches the highest-numbered f_hid interface to ffs when only the HID budget is short', () => {
    const r = releasePlan(APPLIED, [HID(1), HID(2)], true);
    expect(r.ok).toBe(true);
    if (r.ok) expect(r).toMatchObject({ released: ['storage'], in: 5, out: 2 });
  });

  it('still reports endpoints_full when the gap includes IN or OUT', () => {
    const free = { ...APPLIED, storage: false, telemetry: false, companion: false };
    const r = releasePlan(free, [HID(1), HID(2), HID(3), HID(4)], true);
    expect(r.ok).toBe(false);
    if (!r.ok) expect(r.missing).toEqual({ in_missing: 1, out_missing: 0, hid_missing: 2 });
  });
});
