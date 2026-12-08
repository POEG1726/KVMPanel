import { isIP } from 'node:net';
import type { FastifyInstance, FastifyReply, FastifyRequest } from 'fastify';
import { requirePerm, sendError } from './auth.js';
import { usbBudget, EP_IN, EP_OUT, type UsbConfig } from '../usb.js';
import type { State } from '../state.js';

/** f_hid instances are capped at HIDG_MINORS = 4. */
export const HID_MAX = 4;

export type SessionState = 'idle' | 'probing' | 'ready' | 'switching' | 'active' | 'restoring';

export interface PtInterface {
  number: number;
  class: number;
  subclass: number;
  protocol: number;
  backend: 'hid' | 'ffs' | null;
  reason: string | null;
  in: number;
  out: number;
}

export interface PtDevice {
  vendor: number;
  product: number;
  speed: 'low' | 'full' | 'high';
  interfaces: PtInterface[];
}

/** The plan view kvmd stores and returns: released functions plus total IN/OUT use (no HID). */
export interface PtPlan {
  released: string[];
  in: number;
  out: number;
}

/** Session as GET /api/usb/passthrough serialises it: every field present, unused ones null. */
export interface PassthroughSession {
  state: SessionState;
  server: string | null;
  busid: string | null;
  device: PtDevice | null;
  plan: PtPlan | null;
  error: string | null;
}

export const idleSession = (): PassthroughSession => ({
  state: 'idle', server: null, busid: null, device: null, plan: null, error: null,
});

const busy = (s: PassthroughSession) => s.state === 'switching' || s.state === 'active' || s.state === 'restoring';

/** Same convention as the update source: a `.invalid` host cannot be reached, like a proxy timeout. */
const unreachable = (server: string) => server.slice(0, server.lastIndexOf(':')).endsWith('.invalid');

/** kvmd wraps every proxy failure in this shape (passthrough.rs proxy_error). */
const proxyFail = (reply: FastifyReply, reason: string) =>
  sendError(reply, 502, 'passthrough_unreachable', { reason });

/** Mirrors kvmd passthrough::server: host:port, host chars or bracketed IPv6, port 1-65535, at most 260 chars. */
function validServer(v: unknown): v is string {
  if (typeof v !== 'string' || v.length === 0 || v.length > 260) return false;
  const cut = v.lastIndexOf(':');
  if (cut < 0) return false;
  const host = v.slice(0, cut);
  const port = v.slice(cut + 1);
  // Bracketed hosts must parse as IPv6 exactly like Ipv6Addr::parse (no zones); plain hosts keep to
  // kvmd's own character set, which also rejects unbracketed IPv6 (its ':' is not allowed).
  const hostOk = host.startsWith('[') && host.endsWith(']')
    ? isIP(host.slice(1, -1)) === 6
    : host.length > 0 && /^[A-Za-z0-9._-]+$/.test(host);
  return hostOk && /^[0-9]{1,5}$/.test(port) && Number(port) >= 1 && Number(port) <= 65535;
}

/** Mirrors kvmd's probe busid check: 1-31 chars of letters, digits and `._-`. */
function validBusid(v: unknown): v is string {
  return typeof v === 'string' && v.length > 0 && v.length <= 31 && /^[A-Za-z0-9._-]+$/.test(v);
}

/** Fake export: a YubiKey 5 NFC (boot keyboard OTP, FIDO HID, CCID). */
const YUBIKEY = {
  path: 'usb1/1-1', busid: '1-1', busnum: 1, devnum: 7, speed: 2,
  id_vendor: 0x1050, id_product: 0x0407, bcd_device: 0x5405,
  class: 0, subclass: 0, protocol: 0,
  configuration_value: 1, num_configurations: 1, num_interfaces: 3,
  interfaces: [[3, 1, 1], [3, 0, 0], [11, 0, 0]],
};

/** classify() of that device per design 5.3: only the FIDO HID interface may pass through. */
const YUBIKEY_PROBED: PtDevice = {
  vendor: 0x1050, product: 0x0407, speed: 'full',
  interfaces: [
    { number: 0, class: 3, subclass: 1, protocol: 1, backend: null, reason: 'boot_keyboard_or_mouse', in: 0, out: 0 },
    { number: 1, class: 3, subclass: 0, protocol: 0, backend: 'hid', reason: null, in: 1, out: 1 },
    { number: 2, class: 11, subclass: 0, protocol: 0, backend: null, reason: 'smart_card', in: 1, out: 1 },
  ],
};

/** f_hid instances of a gadget set, matching kvmpanel-gadget (Task 3). */
export function hidInstances(u: UsbConfig): number {
  let n = u.keyboard ? 1 : 0;
  n += u.mouse_merge && u.mouse_rel && u.mouse_abs ? 1 : Number(u.mouse_rel) + Number(u.mouse_abs);
  if ((u.telemetry || u.companion) && !u.mouse_abs) n += 1;
  return n;
}

interface Need { in: number; out: number; hid: number }
interface Missing { in_missing: number; out_missing: number; hid_missing: number }

export type PlanResult =
  | { ok: true; released: string[]; in: number; out: number }
  | { ok: false; missing: Missing };

/** One budget::plan attempt (Task 3): fixed release order; storage only when free. */
function budgetPlan(applied: UsbConfig, need: Need, storageFree: boolean) {
  const cur = structuredClone(applied);
  const released: string[] = [];
  const total = (u: UsbConfig): Need => {
    const b = usbBudget(u as never);
    return { in: b.in + need.in, out: b.out + need.out, hid: hidInstances(u) + need.hid };
  };
  const fits = (u: UsbConfig) => {
    const t = total(u);
    return t.in <= EP_IN && t.out <= EP_OUT && t.hid <= HID_MAX;
  };
  if (!fits(cur)) {
    const steps: [string, () => boolean][] = [
      ['microphone', () => (cur.microphone ? ((cur.microphone = false), true) : false)],
      ['acm', () => (cur.acm ? ((cur.acm = false), true) : false)],
      ['net', () => (cur.net ? ((cur.net = false), true) : false)],
      ['mouse_merge', () => (cur.mouse_rel && cur.mouse_abs && !cur.mouse_merge ? ((cur.mouse_merge = true), true) : false)],
      ['storage', () => (cur.storage && storageFree ? ((cur.storage = false), true) : false)],
    ];
    for (const [name, release] of steps) {
      if (!release()) continue;
      released.push(name);
      if (fits(cur)) break;
    }
  }
  const t = total(cur);
  if (fits(cur)) return { fits: true, released, in: t.in, out: t.out, missing: null as Missing | null };
  const max = structuredClone(applied);
  max.microphone = false; max.acm = false; max.net = false;
  if (max.mouse_rel && max.mouse_abs) max.mouse_merge = true;
  if (storageFree) max.storage = false;
  const mt = total(max);
  return {
    fits: false,
    released,
    in: t.in,
    out: t.out,
    missing: {
      in_missing: Math.max(0, mt.in - EP_IN),
      out_missing: Math.max(0, mt.out - EP_OUT),
      hid_missing: Math.max(0, mt.hid - HID_MAX),
    },
  };
}

/**
 * Mirrors kvmd select_plan (Task 8): try the Task 3 plan first; when only the HID budget is short,
 * switch the highest-numbered selected f_hid interfaces to ffs one by one; report the first gap otherwise.
 */
export function releasePlan(applied: UsbConfig, interfaces: PtInterface[], storageFree: boolean): PlanResult {
  const need: Need = interfaces.reduce<Need>(
    (a, i) => ({ in: a.in + i.in, out: a.out + i.out, hid: a.hid + (i.backend === 'hid' ? 1 : 0) }),
    { in: 0, out: 0, hid: 0 },
  );
  const first = budgetPlan(applied, need, storageFree);
  if (first.fits) return { ok: true, released: first.released, in: first.in, out: first.out };
  const gap = first.missing!;
  if (gap.in_missing !== 0 || gap.out_missing !== 0) return { ok: false, missing: gap };
  // kvmd flips the highest-numbered f_hid selections first; only their count feeds the budget.
  const flippable = interfaces.filter((i) => i.backend === 'hid').length;
  for (let flips = 1; flips <= flippable; flips++) {
    const retry = budgetPlan(applied, { ...need, hid: need.hid - flips }, storageFree);
    if (retry.fits) return { ok: true, released: retry.released, in: retry.in, out: retry.out };
  }
  return { ok: false, missing: gap };
}

/** Remote USB (USB/IP) passthrough, mirroring kvmd's routes: own request validation with the backend's error codes. */
export function registerPassthrough(app: FastifyInstance, state: State) {
  const p = () => state.passthrough;
  const bodyOf = (req: FastifyRequest): Record<string, unknown> =>
    typeof req.body === 'object' && req.body !== null ? req.body as Record<string, unknown> : {};

  app.get('/api/usb/passthrough', { preHandler: requirePerm(state, 'usb') }, async () => ({ ...p() }));

  app.post('/api/usb/passthrough/devices', { preHandler: requirePerm(state, 'usb') }, async (req, reply) => {
    const { server } = bodyOf(req);
    if (!validServer(server)) return sendError(reply, 400, 'invalid_server');
    if (unreachable(server)) return proxyFail(reply, 'proxy_timeout');
    return { devices: [structuredClone(YUBIKEY)] };
  });

  app.post('/api/usb/passthrough/probe', { preHandler: requirePerm(state, 'usb') }, async (req, reply) => {
    const { server, busid } = bodyOf(req);
    if (!validServer(server)) return sendError(reply, 400, 'invalid_server');
    if (!validBusid(busid)) return sendError(reply, 400, 'invalid_busid');
    if (busy(p())) return sendError(reply, 409, 'passthrough_active');
    if (unreachable(server) || busid !== YUBIKEY.busid) {
      // The proxy cannot attach the device: kvmd answers 502 and leaves idle with the reason recorded.
      const reason = unreachable(server) ? 'proxy_timeout' : 'proxy_spawn';
      state.passthrough = { ...idleSession(), error: reason };
      state.events.emit('usb_passthrough');
      return proxyFail(reply, reason);
    }
    // A previous ready probe is replaced, like kvmd ending its old session first.
    state.passthrough = {
      state: 'ready', server, busid,
      device: structuredClone(YUBIKEY_PROBED), plan: null, error: null,
    };
    state.events.emit('usb_passthrough');
    return structuredClone(state.passthrough.device!);
  });

  app.post('/api/usb/passthrough/connect', { preHandler: requirePerm(state, 'usb') }, async (req, reply) => {
    const body = bodyOf(req);
    const numbers = body.interfaces;
    const shapeOk = Array.isArray(numbers) && numbers.length >= 1 && numbers.length <= 256
      && numbers.every((n) => typeof n === 'number' && Number.isInteger(n) && n >= 0 && n <= 255)
      && new Set(numbers).size === numbers.length;
    if (!shapeOk) return sendError(reply, 400, 'invalid_interfaces');
    if (typeof body.dry_run !== 'boolean') return sendError(reply, 400, 'invalid_dry_run');
    const s = p();
    if (s.state === 'idle') return sendError(reply, 409, 'passthrough_not_ready');
    if (s.state !== 'ready') return sendError(reply, 409, 'passthrough_active');
    const picked: PtInterface[] = [];
    for (const n of numbers as number[]) {
      const iface = s.device!.interfaces.find((i) => i.number === n);
      if (!iface) return sendError(reply, 400, 'invalid_interfaces');
      if (iface.backend === null) return sendError(reply, 400, 'unsupported_interface');
      picked.push(iface);
    }
    const storageFree = state.media.mounted === null && !state.share.exported_to_host;
    const r = releasePlan(state.usbApplied as never, picked, storageFree);
    if (!r.ok) return sendError(reply, 409, 'endpoints_full', { ...r.missing });
    const plan: PtPlan = { released: r.released, in: r.in, out: r.out };
    s.plan = plan;
    // Real dry runs emit the state event too, since the stored plan changed.
    state.events.emit('usb_passthrough');
    if (body.dry_run) return { plan };
    s.state = 'active';
    state.events.emit('usb_passthrough');
    state.events.emit('usb_reenumerated');
    return { plan };
  });

  app.post('/api/usb/passthrough/disconnect', { preHandler: requirePerm(state, 'usb') }, async () => {
    const was = p().state;
    state.passthrough = idleSession();
    if (was !== 'idle') {
      state.events.emit('usb_passthrough');
      if (was === 'active') state.events.emit('usb_reenumerated');
    }
    return { state: 'idle' };
  });
}
