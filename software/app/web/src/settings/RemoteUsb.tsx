import { useEffect, useState } from 'react';
import { useQuery, useQueryClient } from '@tanstack/react-query';
import { useTranslation } from 'react-i18next';
import { ApiError, api, unwrap } from '../api/client';
import type { components } from '../api/schema';
import { onUsbPassthrough } from '../api/usbEvents';
import { errorText } from '../console/menus/hooks';
import { Button } from '../ui';
import { Alert, Group, Row, TextField } from './fields';
import s from './settings.module.css';

type Status = components['schemas']['PassthroughStatus'];
type ExportedDevice = components['schemas']['PassthroughExportedDevice'];
type ProbedDevice = components['schemas']['PassthroughDevice'];
type Iface = components['schemas']['PassthroughInterface'];
type Plan = components['schemas']['PassthroughPlan'];

const PT_KEY = ['usb', 'passthrough'] as const;
const DEFAULT_SERVER = '127.0.0.1:3240';

/** What GET /api/usb/passthrough answers when no session runs; the disconnect reply updates the cache with it. */
const IDLE_STATUS: Status = { state: 'idle', server: null, busid: null, device: null, plan: null, error: null };

const hex4 = (n: number) => n.toString(16).padStart(4, '0');
const hex2 = (n: number) => n.toString(16).padStart(2, '0');

/**
 * Value identity of a probed device, so a fresh GET of the same device (new object, same fields)
 * is not mistaken for another client replacing the probe with an equally-described one.
 */
function deviceKey(d: ProbedDevice): string {
  return JSON.stringify([
    d.vendor, d.product, d.speed,
    d.interfaces.map((i) => [i.number, i.class, i.subclass, i.protocol, i.backend, i.reason, i.in, i.out]),
  ]);
}

/** The probe this page made, pinned with everything the preview was based on. */
interface Probe {
  server: string;
  busid: string;
  device: ProbedDevice;
}

/** True when `live` is still the session this page probed, by value not object identity. */
function sameProbe(probe: Probe, live: Status): boolean {
  return (live.state === 'ready' || live.state === 'probing')
    && live.device !== null && live.server === probe.server && live.busid === probe.busid
    && deviceKey(live.device) === deviceKey(probe.device);
}

/** End the session; the 200 only ever answers idle, so write it into the cache instead of refetching. */
async function disconnectSession(qc: ReturnType<typeof useQueryClient>): Promise<void> {
  await unwrap(api.POST('/api/usb/passthrough/disconnect'));
  qc.setQueryData<Status>(PT_KEY, { ...IDLE_STATUS });
}

function usePassthroughStatus() {
  return useQuery({ queryKey: PT_KEY, queryFn: () => unwrap(api.GET('/api/usb/passthrough')) });
}

/** Active session banner, shown at the top of the USB functions page while a device is live (design 5.5). */
export function RemoteUsbBanner() {
  const { t } = useTranslation();
  const qc = useQueryClient();
  const status = usePassthroughStatus();
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const st = status.data;
  if (!st || st.state !== 'active') return null;
  const d = st.device;
  const disconnect = async () => {
    setBusy(true);
    setError(null);
    try {
      await disconnectSession(qc);
    } catch (e) {
      setError(errorText(t, e));
    } finally {
      setBusy(false);
    }
  };
  return (
    <Group title={t('settings.usb.remote.title')}>
      <div className={s.actions}>
        <span role="status">{t('settings.usb.remote.connected', { device: d ? `${hex4(d.vendor)}:${hex4(d.product)}` : (st.busid ?? '') })}</span>
        <Button disabled={busy} onClick={() => void disconnect()}>{t('settings.usb.remote.disconnect')}</Button>
      </div>
      <Alert message={error} />
    </Group>
  );
}

/**
 * Remote USB (USB/IP) passthrough at the bottom of the USB functions page (design 5.5).
 * Picking and the preview always belong to the probe snapshot this page took: a session that moved
 * to another server, busid or device descriptor clears the selection instead of silently re-pointing
 * it, and every submit re-checks the live session against the snapshot first. The HTTP API has no
 * session token, so that check only narrows the window in which another client can replace the
 * probe between the check and the connect POST; it is not an atomic guard against it.
 */
export function RemoteUsb() {
  const { t } = useTranslation();
  const qc = useQueryClient();
  const status = usePassthroughStatus();

  // The one usb_passthrough subscription for the whole section (banner included, since the banner
  // shares this query): the server pushes it on every session change, from this client or another.
  useEffect(() => onUsbPassthrough(() => void qc.invalidateQueries({ queryKey: PT_KEY })), [qc]);

  const [server, setServer] = useState(DEFAULT_SERVER);
  const [devices, setDevices] = useState<ExportedDevice[] | null>(null);
  const [busid, setBusid] = useState('');
  const [probe, setProbe] = useState<Probe | null>(null);
  const [picked, setPicked] = useState<number[]>([]);
  const [plan, setPlan] = useState<Plan | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);

  const st = status.data;

  // A known session change (WS push, refetch, our own refresh) drops a preview whose probe is gone.
  // `busy` skips this while one of our own requests is in flight: a usb_passthrough event caused by
  // our own probe can reach the client before that probe's HTTP response does.
  useEffect(() => {
    if (!st || busy || !probe) return;
    // kvmd passes through probing (no device yet) while our probe imports the device; matching
    // identifiers mean it is still ours, so wait for the answer instead of clearing the preview.
    if (st.state === 'probing' && st.server === probe.server && st.busid === probe.busid) return;
    if (!sameProbe(probe, st)) {
      setProbe(null);
      setPicked([]);
      setPlan(null);
      setError(t('settings.usb.remote.sessionChanged'));
    }
  }, [st, busy, probe, t]);

  const clearSelection = () => {
    setProbe(null);
    setPicked([]);
    setPlan(null);
  };

  const run = async (fn: () => Promise<void>) => {
    setBusy(true);
    setError(null);
    try {
      await fn();
    } catch (e) {
      // The connect shortfall names HID too, unlike the generic endpoints_full text.
      setError(e instanceof ApiError && e.code === 'endpoints_full' && e.detail
        ? t('settings.usb.remote.endpointsFull', e.detail as Record<string, string>)
        : errorText(t, e));
    } finally {
      setBusy(false);
    }
  };

  /**
   * Re-read the live session before submitting anything against the snapshot; on any mismatch the
   * stale preview is cleared and the user is told to read the interfaces again, without a POST.
   * Narrows (never closes) the replace race, because the contract has no session token.
   */
  const preflight = async (): Promise<boolean> => {
    const live = await qc.fetchQuery({ queryKey: PT_KEY, queryFn: () => unwrap(api.GET('/api/usb/passthrough')) });
    if (probe && sameProbe(probe, live)) return true;
    clearSelection();
    setError(t('settings.usb.remote.sessionChanged'));
    return false;
  };

  const changeServer = (next: string) => {
    setServer(next);
    setDevices(null);
    setBusid('');
    clearSelection();
  };

  const list = () => run(async () => {
    // Anything listed or probed so far belongs to the previous listing; drop it before the request.
    setDevices(null);
    setBusid('');
    clearSelection();
    const r = await unwrap(api.POST('/api/usb/passthrough/devices', { body: { server } }));
    setDevices(r.devices);
    setBusid(r.devices[0]?.busid ?? '');
  });

  const probeDevice = () => run(async () => {
    clearSelection();
    const device = await unwrap(api.POST('/api/usb/passthrough/probe', { body: { server, busid } }));
    setProbe({ server, busid, device });
    // One refresh so the session state and this probe are in step; the WS push only covers elsewhere.
    await qc.invalidateQueries({ queryKey: PT_KEY });
  });

  const selectDevice = (next: string) => {
    setBusid(next);
    clearSelection();
  };

  const toggle = (n: number) => run(async () => {
    const next = picked.includes(n) ? picked.filter((x) => x !== n) : [...picked, n];
    setPicked(next);
    setPlan(null);
    if (!next.length) return;
    if (!(await preflight())) return;
    setPlan((await unwrap(api.POST('/api/usb/passthrough/connect', { body: { interfaces: next, dry_run: true } }))).plan);
  });

  const connect = () => run(async () => {
    if (!(await preflight())) return;
    await unwrap(api.POST('/api/usb/passthrough/connect', { body: { interfaces: picked, dry_run: false } }));
    // Nothing of this selection survives the switch; the banner takes over from the status query.
    clearSelection();
    await qc.invalidateQueries({ queryKey: PT_KEY });
  });

  const cancel = () => run(async () => {
    await disconnectSession(qc);
    // Our own cancel ends the probe; reconcile must stay silent, not report a foreign change.
    clearSelection();
  });

  if (status.isPending) return null;

  // While a device is live the banner at the page top owns the session.
  if (st?.state === 'active') return null;

  const ifLabel = (i: Iface) => {
    const name = t(`settings.usb.remote.class.${i.class}`, { defaultValue: t('settings.usb.remote.classOther', { cls: hex2(i.class) }) });
    return `${name} ${hex2(i.class)}/${hex2(i.subclass)}/${hex2(i.protocol)} · IN ${i.in} · OUT ${i.out}`;
  };

  const offList = plan ? plan.released.filter((r) => r !== 'mouse_merge') : [];

  return (
    <Group title={t('settings.usb.remote.title')}>
      <Row label={t('settings.usb.remote.server')} hint={t('settings.usb.remote.serverHint')}>
        <TextField label={t('settings.usb.remote.server')} value={server} onCommit={changeServer} width={190} disabled={busy} />
        <Button disabled={busy} onClick={() => void list()}>{t('settings.usb.remote.list')}</Button>
      </Row>
      {devices && (
        <Row label={t('settings.usb.remote.devices')}>
          <span>
            {devices.map((d) => (
              <label key={d.busid}>
                <input type="radio" name="pt-device" disabled={busy} checked={busid === d.busid} onChange={() => selectDevice(d.busid)} />
                {` ${hex4(d.id_vendor)}:${hex4(d.id_product)} · ${d.busid}`}
              </label>
            ))}
          </span>
          <Button disabled={busy || !busid} onClick={() => void probeDevice()}>{t('settings.usb.remote.probe')}</Button>
        </Row>
      )}
      {probe && (
        <Row label={t('settings.usb.remote.interfaces')}>
          <span>
            {probe.device.interfaces.map((i) => (
              <span key={i.number} data-testid={`pt-if-${i.number}`} style={{ display: 'block' }}>
                <label>
                  <input type="checkbox" checked={picked.includes(i.number)} disabled={i.backend === null || busy} onChange={() => void toggle(i.number)} />
                  {` ${ifLabel(i)}`}
                </label>
                {i.backend === null && i.reason && <small className={s.muted}>{` ${t(`settings.usb.remote.reason.${i.reason}`)}`}</small>}
              </span>
            ))}
          </span>
        </Row>
      )}
      {picked.length > 0 && (
        <div role="status" data-testid="pt-preview" className={s.muted}>
          {plan ? (
            <>
              {offList.length > 0 && (
                <div>{t('settings.usb.remote.released', { features: offList.map((r) => t(`settings.usb.feature.${r}`)).join(', ') })}</div>
              )}
              {/* mouse_merge in the plan means merging the mice, not turning a function off. */}
              {plan.released.includes('mouse_merge') && <div>{t('settings.usb.remote.mouseMerged')}</div>}
              {plan.released.length === 0 && <div>{t('settings.usb.remote.releasedNone')}</div>}
              <div>{t('settings.usb.remote.tempPlan', { in: plan.in, out: plan.out })}</div>
            </>
          ) : null}
        </div>
      )}
      <div className={s.actions}>
        <Button variant="primary" disabled={busy || !plan || !probe || st?.state !== 'ready'} onClick={() => void connect()}>
          {t('settings.usb.remote.connect')}
        </Button>
        {st?.state === 'ready' && (
          <Button disabled={busy} onClick={() => void cancel()}>{t('settings.usb.remote.cancel')}</Button>
        )}
      </div>
      <Alert message={error ?? (status.isError ? errorText(t, status.error) : null)} />
    </Group>
  );
}
