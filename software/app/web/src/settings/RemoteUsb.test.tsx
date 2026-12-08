import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import type { ReactElement } from 'react';
import { QueryClient, QueryClientProvider } from '@tanstack/react-query';
import { cleanup, fireEvent, render, screen, waitFor, within } from '@testing-library/react';
import i18n from '../i18n';
import { configureApi } from '../api/client';
import { closeAllSockets, configureSockets } from '../api/socket';
import { useEvents } from '../api/useEvents';
import { browserFetch, loginAs, startMock, wsFactory } from '../../test/mock';
import { RemoteUsb, RemoteUsbBanner } from './RemoteUsb';

let mock: Awaited<ReturnType<typeof startMock>>;
let jar: ReturnType<typeof browserFetch>;
/** Every HTTP request the components made: `METHOD /path` plus the parsed JSON body. */
let requests: { key: string; body: unknown }[];
let qc: QueryClient;
/** When set, GET /api/usb/passthrough answers describe the device with this vendor instead. */
let fakeVendor: number | null;
/** When set, dry-run connect replies report these released functions instead of the real plan. */
let fakeReleased: string[] | null;

/** The page mounts the banner on top and the form at the bottom; the WS variant lives inside useEvents. */
function Plain() {
  return (
    <>
      <RemoteUsbBanner />
      <RemoteUsb />
    </>
  );
}

function WithWs() {
  useEvents();
  return <Plain />;
}

function mount(harness: () => ReactElement = Plain) {
  qc = new QueryClient({ defaultOptions: { queries: { retry: false } } });
  const Comp = harness;
  return render(
    <QueryClientProvider client={qc}>
      <Comp />
    </QueryClientProvider>,
  );
}

beforeEach(async () => {
  mock = await startMock();
  requests = [];
  fakeVendor = null;
  fakeReleased = null;
  jar = browserFetch(mock.url, await loginAs(mock.url, 'admin', 'admin'));
  configureApi({
    fetch: async (input, init) => {
      const req = new Request(input, init);
      const text = await req.clone().text();
      const path = new URL(req.url).pathname;
      requests.push({ key: `${req.method} ${path}`, body: text && text.startsWith('{') ? JSON.parse(text) : undefined });
      const res = await jar.fetch(req);
      if (req.method === 'GET' && path === '/api/usb/passthrough' && fakeVendor !== null) {
        const data = await res.clone().json();
        if (data && typeof data.device?.vendor === 'number') data.device.vendor = fakeVendor;
        return new Response(JSON.stringify(data), { status: res.status, headers: { 'content-type': 'application/json' } });
      }
      if (req.method === 'POST' && path === '/api/usb/passthrough/connect' && fakeReleased !== null
        && text.includes('"dry_run":true')) {
        const data = await res.clone().json();
        if (data?.plan) data.plan.released = fakeReleased;
        return new Response(JSON.stringify(data), { status: res.status, headers: { 'content-type': 'application/json' } });
      }
      return res;
    },
  });
  await i18n.changeLanguage('en');
});

afterEach(async () => {
  cleanup();
  configureApi({});
  configureSockets({});
  closeAllSockets();
  await mock.close();
});

const calls = (path: string, dryRun?: boolean) =>
  requests.filter((r) => r.key === `POST ${path}`
    && (dryRun === undefined || (r.body as { dry_run?: boolean }).dry_run === dryRun));

/** POST as a second client of the same mock, outside the components' request log. */
async function post(ck: string, path: string, body?: unknown): Promise<number> {
  return (await fetch(mock.url + path, {
    method: 'POST',
    headers: { 'content-type': 'application/json', cookie: ck },
    body: JSON.stringify(body ?? {}),
  })).status;
}

async function listAndProbe() {
  // The section renders once the first GET /api/usb/passthrough has answered.
  fireEvent.click(await screen.findByRole('button', { name: 'List devices' }));
  fireEvent.click(await screen.findByRole('radio', { name: /1050:0407/ }));
  fireEvent.click(screen.getByRole('button', { name: 'Read interfaces' }));
}

async function checkFido() {
  fireEvent.click(within(await screen.findByTestId('pt-if-1')).getByRole('checkbox'));
  const preview = screen.getByTestId('pt-preview');
  await waitFor(() => expect(preview).toHaveTextContent('IN 5/5'));
  return preview;
}

describe('Remote USB passthrough', () => {
  it('previews releasing the microphone when only the FIDO interface is checked', async () => {
    mount();
    const field = await screen.findByLabelText('USB/IP server');
    expect(field).toHaveValue('127.0.0.1:3240');
    await listAndProbe();

    // The boot keyboard and the CCID interfaces are greyed out, each with its reason.
    const otp = await screen.findByTestId('pt-if-0');
    expect(within(otp).getByRole('checkbox')).toBeDisabled();
    expect(otp).toHaveTextContent(/boot keyboard or mouse/);
    const ccid = screen.getByTestId('pt-if-2');
    expect(within(ccid).getByRole('checkbox')).toBeDisabled();
    expect(ccid).toHaveTextContent('CCID');

    const preview = await checkFido();
    expect(preview).toHaveTextContent('Temporarily off: USB microphone');
    expect(preview).toHaveTextContent('IN 5/5');
    expect(calls('/api/usb/passthrough/connect', true).map((r) => r.body)).toEqual([{ interfaces: [1], dry_run: true }]);
  });

  it('connects after the preview and then offers Disconnect', async () => {
    mount();
    await listAndProbe();
    await checkFido();
    fireEvent.click(screen.getByRole('button', { name: 'Connect' }));
    await screen.findByText(/Remote device connected/);
    expect(calls('/api/usb/passthrough/connect', false).map((r) => r.body)).toEqual([{ interfaces: [1], dry_run: false }]);

    // The banner's button may still be disabled while the connect request settles; click only once live.
    const button = await screen.findByRole('button', { name: 'Disconnect' });
    await waitFor(() => expect(button).toBeEnabled());
    fireEvent.click(button);
    await waitFor(() => expect(screen.queryByText(/Remote device connected/)).toBeNull());
    expect(await screen.findByRole('button', { name: 'List devices' })).toBeEnabled();
    // The ended session leaves no clickable old plan behind, and disconnect was sent exactly once.
    expect(screen.queryByTestId('pt-preview')).toBeNull();
    expect(screen.getByRole('button', { name: 'Connect' })).toBeDisabled();
    expect(calls('/api/usb/passthrough/disconnect')).toHaveLength(1);
  });

  it('invalidates the preview when the server address changes', async () => {
    mount();
    await listAndProbe();
    await checkFido();
    const before = calls('/api/usb/passthrough/connect').length;

    // Committing a new address drops the old selection and plan right away...
    const field = screen.getByLabelText('USB/IP server');
    fireEvent.change(field, { target: { value: 'other.invalid:3240' } });
    fireEvent.blur(field);
    expect(screen.queryByTestId('pt-preview')).toBeNull();
    expect(screen.getByRole('button', { name: 'Connect' })).toBeDisabled();

    // ...and a failed listing for the new address must not restore any way to connect.
    fireEvent.click(screen.getByRole('button', { name: 'List devices' }));
    await screen.findByRole('alert');
    expect(screen.queryByTestId('pt-preview')).toBeNull();
    expect(screen.getByRole('button', { name: 'Connect' })).toBeDisabled();
    expect(calls('/api/usb/passthrough/connect')).toHaveLength(before);
    expect(calls('/api/usb/passthrough/connect', false)).toHaveLength(0);
  });

  it('refuses to connect a stale preview after another client replaces the probe', async () => {
    // No WS here: the page cannot hear about the replacement, so Connect itself re-checks the session.
    mount();
    await listAndProbe();
    await checkFido();
    const ck = await loginAs(mock.url, 'admin', 'admin');
    expect(await post(ck, '/api/usb/passthrough/probe', { server: 'mirror.example:3240', busid: '1-1' })).toBe(200);

    fireEvent.click(screen.getByRole('button', { name: 'Connect' }));
    await waitFor(() => expect(screen.getByRole('alert')).toHaveTextContent(/session changed/i));
    expect(screen.queryByTestId('pt-preview')).toBeNull();
    expect(screen.getByRole('button', { name: 'Connect' })).toBeDisabled();
    expect(calls('/api/usb/passthrough/connect', false)).toHaveLength(0);
  });

  it('describes a temporary mouse merge without saying it is disabled', async () => {
    // budget.rs reaches mouse_merge only under IN pressure the single YubiKey cannot create in the
    // mock, so the dry-run reply is faked to a mixed plan and the wording is what is asserted.
    fakeReleased = ['microphone', 'mouse_merge'];
    mount();
    await listAndProbe();
    const preview = await checkFido();
    expect(preview).toHaveTextContent('Temporarily off:');
    expect(preview).toHaveTextContent(/USB microphone/);
    // mouse_merge means merging, not switching off: its own sentence, never the off-list label.
    expect(preview).toHaveTextContent(/temporarily merged/i);
    expect(preview).not.toHaveTextContent('Merge the two mice');
  });

  it('refuses to connect when only rejected interfaces could be picked', async () => {
    mount();
    await listAndProbe();
    // Rejected interfaces cannot be checked at all, so no dry run is ever sent.
    expect(within(await screen.findByTestId('pt-if-0')).getByRole('checkbox')).toBeDisabled();
    expect(calls('/api/usb/passthrough/connect', true)).toHaveLength(0);
  });

  it('shows why an unreachable server failed the listing', async () => {
    mount();
    const field = await screen.findByLabelText('USB/IP server');
    fireEvent.change(field, { target: { value: 'key.invalid:3240' } });
    fireEvent.blur(field);
    fireEvent.click(screen.getByRole('button', { name: 'List devices' }));
    await screen.findByRole('alert');
    expect(screen.getByRole('alert')).toHaveTextContent('USB/IP server cannot be reached');
  });

  it('refreshes session state on the usb_passthrough WebSocket event', async () => {
    configureSockets({ base: mock.url, create: wsFactory(await loginAs(mock.url, 'admin', 'admin')) });
    mount(WithWs);
    await listAndProbe();
    await checkFido();
    const ck = await loginAs(mock.url, 'admin', 'admin');

    // Same address and busid, but the session now describes a different device (only the status
    // answer is faked at the fetch layer): a descriptor mismatch must kill the old preview too.
    fakeVendor = 0x2341;
    expect(await post(ck, '/api/usb/passthrough/probe', { server: '127.0.0.1:3240', busid: '1-1' })).toBe(200);
    await waitFor(() => expect(screen.queryByTestId('pt-preview')).toBeNull(), { timeout: 5000 });
    expect(screen.getByRole('button', { name: 'Connect' })).toBeDisabled();
    fakeVendor = null;

    // The second client now connects the real fixture; only the WS push informs the page.
    expect(await post(ck, '/api/usb/passthrough/connect', { interfaces: [1], dry_run: false })).toBe(200);
    await waitFor(() => expect(screen.queryByText(/Remote device connected/)).not.toBeNull(), { timeout: 5000 });
    // The moved session cleared the local preview: the page cannot still connect its old plan.
    expect(screen.queryByTestId('pt-preview')).toBeNull();

    const button = await screen.findByRole('button', { name: 'Disconnect' });
    await waitFor(() => expect(button).toBeEnabled());
    fireEvent.click(button);
    await waitFor(() => expect(screen.queryByText(/Remote device connected/)).toBeNull());
    expect(await screen.findByRole('button', { name: 'List devices' })).toBeEnabled();
    expect(screen.queryByTestId('pt-preview')).toBeNull();
    // And it does not reconnect on its own: this page never sent a real connect.
    expect(calls('/api/usb/passthrough/connect', false)).toHaveLength(0);
  });
});
