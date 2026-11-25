import { useEffect, useState, type ChangeEvent } from 'react';
import { skipToken, useQuery, useQueryClient } from '@tanstack/react-query';
import { useTranslation } from 'react-i18next';
import { ApiError, api, unwrap } from '../../api/client';
import { sha256File } from '../../api/fileHash';
import type { components, operations } from '../../api/schema';
import { errorText, useRun } from '../../console/menus/hooks';
import { Button, ConfirmDialog, Select, Switch, toast } from '../../ui';
import { Alert, Group, Row, TextField } from '../fields';
import s from '../settings.module.css';

const UPDATE_KEY = ['update'] as const;
export const JOB_POLL_MS = 1000;

const ACTIVE_JOB_KEY = ['update', 'activeJob'] as const;
const NOTIFIED_JOB_KEY = ['update', 'notifiedJob'] as const;
const MIB = 1024 * 1024;
const SHA256 = /^[0-9a-f]{64}$/i;
type UpdateInfo = operations['getUpdate']['responses'][200]['content']['application/json'];
type UpdateSettings = components['schemas']['UpdateSettings'];
type Installation = { phase: 'idle' | 'submitting' } | { phase: 'tracking'; jobId: string } | { phase: 'failed'; error: unknown };

function packageKind(name: string) {
  const file = name.toLowerCase();
  return file.endsWith('.kvs') ? 'system' : file.endsWith('.tar') ? 'app' : undefined;
}

function stcVersion(value?: string) {
  return value ? [value.slice(0, 2), value.slice(2)].map((byte) => Number.parseInt(byte, 16)).join('.') : '—';
}

/** Update channel and server, online check/install, and offline package upload. */
export function UpdatePage() {
  const { t } = useTranslation();
  const qc = useQueryClient();
  const info = useQuery({
    queryKey: UPDATE_KEY, queryFn: ({ signal }) => unwrap(api.GET('/api/update', { signal })),
    refetchInterval: 60_000,
  });
  const { error, run } = useRun();
  const [settingsBusy, setSettingsBusy] = useState(false);
  // Keep the submission and job visible across page unmounts, until the signed-in session is cleared.
  const installation = useQuery<Installation>({
    queryKey: ACTIVE_JOB_KEY, queryFn: skipToken, initialData: { phase: 'idle' }, gcTime: Infinity,
  }).data;
  const jobId = installation?.phase === 'tracking' ? installation.jobId : undefined;
  const [confirming, setConfirming] = useState(false);
  const [offlineFile, setOfflineFile] = useState<File | null>(null);
  const [expectedSha, setExpectedSha] = useState('');
  const job = useQuery({
    queryKey: ['update', 'job', jobId],
    queryFn: async ({ signal }) => (await unwrap(api.GET('/api/update/jobs/{id}', { signal, params: { path: { id: jobId! } } }))).job,
    enabled: !!jobId,
    refetchInterval: (q) => (q.state.data?.state === 'running' || !q.state.data ? JOB_POLL_MS : false),
  });
  const completedId = job.data?.state === 'done' ? job.data.id : undefined;
  const rebootRequired = job.data?.reboot_required === true;
  useEffect(() => {
    if (completedId && qc.getQueryData(NOTIFIED_JOB_KEY) !== completedId) {
      qc.setQueryData(NOTIFIED_JOB_KEY, completedId);
      toast(t(rebootRequired ? 'settings.update.state.reboot' : 'settings.update.installed'));
      void qc.invalidateQueries({ queryKey: UPDATE_KEY, exact: true });
    }
  }, [completedId, rebootRequired, qc, t]);
  const busy = installation?.phase === 'submitting' || (!!jobId && (job.isPending || job.data?.state === 'running'));

  const d = info.data;
  const stcReports = {
    app: d?.stc?.app ?? job.data?.stc,
    system: d?.stc?.system,
  };
  const changeUpdate = async (task: (current: () => boolean) => Promise<void>) => {
    if (settingsBusy) return;
    const cache = qc.getQueryCache();
    const session = cache.find({ queryKey: UPDATE_KEY, exact: true });
    const current = () => session !== undefined && cache.find({ queryKey: UPDATE_KEY, exact: true }) === session;
    setSettingsBusy(true);
    try {
      await run(() => task(current));
    } finally {
      setSettingsBusy(false);
    }
  };
  const saveSettings = (part: Partial<UpdateSettings>) => d && changeUpdate(async (current) => {
    const response = await api.PUT('/api/update/settings', {
      body: { channel: d.channel, server: d.server, auto_check: d.auto_check,
        check_interval_hours: d.check_interval_hours, ...part },
    });
    if (!current()) return;
    const next = await unwrap(Promise.resolve(response));
    if (!current()) return;
    if (next.channel !== d.channel || next.server !== d.server) {
      qc.setQueryData<UpdateInfo>(UPDATE_KEY, { ...d, ...next, latest: undefined, latest_kind: undefined, check_status: 'unchecked' });
    } else {
      qc.setQueryData<UpdateInfo>(UPDATE_KEY, (old) => old && { ...old, ...next });
    }
    await qc.invalidateQueries({ queryKey: UPDATE_KEY, exact: true });
  });
  const check = () => changeUpdate(async (current) => {
    await qc.cancelQueries({ queryKey: UPDATE_KEY, exact: true });
    if (!current()) return;
    const response = await api.POST('/api/update/check');
    if (!current()) return;
    const r = await unwrap(Promise.resolve(response));
    if (current()) qc.setQueryData<UpdateInfo>(UPDATE_KEY, (old) =>
      old && { ...old, ...r, latest: r.latest, latest_kind: r.latest_kind });
  });
  const pick = (e: ChangeEvent<HTMLInputElement>) => {
    setOfflineFile(e.target.files?.[0] ?? null);
    e.target.value = '';
  };
  const install = async (file?: File, expected?: string) => {
    const cache = qc.getQueryCache();
    const session = cache.find<Installation>({ queryKey: ACTIVE_JOB_KEY });
    if (busy || !installation || !session || session.state.data !== installation) return;
    session.setData({ phase: 'submitting' });
    const current = () => cache.find<Installation>({ queryKey: ACTIVE_JOB_KEY }) === session;
    try {
      if (file) {
        const kind = packageKind(file.name);
        if (!kind) throw new ApiError(415, 'unsupported_type');
        if (file.size > MIB * (kind === 'system' ? 1536 : 256)) throw new ApiError(413, 'too_large');
      }
      if (expected && !SHA256.test(expected)) throw new ApiError(400, 'invalid_sha256');
      const sha = file ? await sha256File(file) : undefined;
      if (!current()) return;
      if (expected && sha !== expected.toLowerCase()) throw new ApiError(422, 'checksum_mismatch');
      const response = file
        ? await api.PUT('/api/update/offline', {
            params: { header: { 'X-Sha256': sha! } },
            body: file as never, bodySerializer: () => file,
            headers: { 'content-type': 'application/octet-stream' },
          })
        : await api.POST('/api/update/apply');
      // Ignore a previous user's late response, including its authentication errors.
      if (!current()) return;
      const result = await unwrap(Promise.resolve(response));
      session.setData({ phase: 'tracking', jobId: result.job.id });
    } catch (error) {
      if (current()) session.setData({ phase: 'failed', error });
    }
  };

  return (
    <>
      <Alert message={info.error ? errorText(t, info.error) : null} />
      {d && (
        <>
          <Group>
            <Row label={t('settings.update.current')}>{d.current}</Row>
            <Row label={t('settings.update.currentSystem')}>{d.current_system}</Row>
            <Row label={t('settings.update.latest')}>
              {d.latest && d.latest_kind ? `${d.latest} · ${t(`settings.update.kind.${d.latest_kind}`)}` : t('settings.update.unknown')}
            </Row>
            <Row label={t('settings.update.checkResult')}>
              <span role="status">{t(`settings.update.checkStatus.${d.check_status}`)}</span>
            </Row>
            <Row label={t('settings.update.channel')}>
              <Select
                label={t('settings.update.channel')}
                value={d.channel}
                options={[
                  { value: 'stable', label: t('settings.update.stable') },
                  { value: 'preview', label: t('settings.update.preview') },
                ]}
                disabled={settingsBusy}
                onChange={(channel) => void saveSettings({ channel })}
              />
            </Row>
            <Row label={t('settings.update.server')}>
              <TextField label={t('settings.update.server')} width={280} value={d.server}
                disabled={settingsBusy} onCommit={(server) => void saveSettings({ server: server.trim() })} />
            </Row>
            <Row label={t('settings.update.autoCheck')} hint={t('settings.update.autoCheckHint')}>
              <Switch label={t('settings.update.autoCheck')} checked={d.auto_check}
                disabled={settingsBusy} onChange={(auto_check) => void saveSettings({ auto_check })} />
            </Row>
            <Row label={t('settings.update.checkInterval')}>
              <TextField label={t('settings.update.checkInterval')} type="number" min={1} max={168} width={80}
                disabled={settingsBusy || !d.auto_check} value={String(d.check_interval_hours)}
                onCommit={(hours) => void saveSettings({ check_interval_hours: Number(hours) })} />
            </Row>
          </Group>
          <div className={s.actions}>
            <Button disabled={settingsBusy} onClick={() => void check()}>{t('settings.update.check')}</Button>
            <Button variant="primary" disabled={busy || settingsBusy} onClick={() => setConfirming(true)}>
              {t('settings.update.install')}
            </Button>
          </div>
          <Group title={t('settings.update.offline')}>
            <Row label={t('settings.update.expectedSha')} hint={t('settings.update.expectedShaHint')}>
              <input className={s.input} type="text" autoComplete="off" spellCheck={false}
                aria-label={t('settings.update.expectedSha')} disabled={busy}
                value={expectedSha} onChange={(e) => setExpectedSha(e.target.value)} size={28} />
            </Row>
            <Row label={t('settings.update.offlineFile')} hint={t('settings.update.offlineHint')}>
              <input type="file" aria-label={t('settings.update.offlineFile')} accept=".tar,.kvs" disabled={busy} onChange={pick} />
            </Row>
          </Group>
        </>
      )}
      {installation?.phase === 'submitting' && <p role="status">{t('settings.update.submitting')}</p>}
      {job.data && (
        <Group title={t('settings.update.progress')}>
          <div className={s.progress} role="progressbar" aria-valuenow={job.data.progress} aria-valuemin={0} aria-valuemax={100}>
            <i style={{ width: `${job.data.progress}%` }} />
          </div>
          <span>{t(`settings.update.state.${rebootRequired ? 'reboot' : job.data.state}`)}</span>
        </Group>
      )}
      {(stcReports.app || stcReports.system) && (
        <Group title={t('settings.update.stc.title')}>
          {(['app', 'system'] as const).map((kind) => {
            const report = stcReports[kind];
            if (!report) return null;
            const hints = [];
            if (report.expected || report.device) {
              hints.push(t('settings.update.stc.versions', {
                expected: stcVersion(report.expected), device: stcVersion(report.device),
              }));
            }
            if (report.firmware_available) hints.push(t('settings.update.stc.firmwareAvailable'));
            return (
              <Row key={kind} label={t(`settings.update.kind.${kind}`)}
                hint={hints.join(' · ')}>
                {t(`settings.update.stc.${report.state}`)}
              </Row>
            );
          })}
        </Group>
      )}
      <Alert message={error ?? (installation?.phase === 'failed' ? errorText(t, installation.error) : job.error ? errorText(t, job.error) : null)} />
      {offlineFile && (
        <ConfirmDialog
          title={t('settings.update.installTitle')}
          message={t(packageKind(offlineFile.name) === 'system' ? 'settings.update.installSystem' : 'settings.update.installMessage')}
          confirmLabel={t('settings.update.install')}
          onCancel={() => setOfflineFile(null)}
          onConfirm={() => {
            const file = offlineFile;
            setOfflineFile(null);
            void install(file, expectedSha.trim());
          }}
        />
      )}
      {confirming && (
        <ConfirmDialog
          title={t('settings.update.installTitle')}
          message={t(d?.latest_kind === 'system' ? 'settings.update.installSystem' : 'settings.update.installOnline')}
          confirmLabel={t('settings.update.install')}
          onCancel={() => setConfirming(false)}
          onConfirm={() => {
            setConfirming(false);
            void install();
          }}
        />
      )}
    </>
  );
}
