import { useState } from 'react';
import { useTranslation } from 'react-i18next';
import { api, unwrap, ApiError } from '../../api/client';
import type { components } from '../../api/schema';
import { Button } from '../../ui';
import { Group, Row } from '../fields';
import s from '../settings.module.css';

type Status = components['schemas']['HostBclkStatus'];

/** BCLK control is retired. The Windows companion no longer publishes this status. */
export const HOST_BCLK_STATUS_VISIBLE = false;

export function HostBclkStatus() {
  const { t } = useTranslation();
  const [status, setStatus] = useState<Status>();
  const [pending, setPending] = useState(false);
  const [error, setError] = useState('');

  async function refresh() {
    setPending(true);
    setError('');
    try {
      setStatus(await unwrap(api.GET('/api/host/bclk')));
    } catch (cause) {
      setStatus(undefined);
      setError(cause instanceof ApiError ? cause.code : 'unknown');
    } finally {
      setPending(false);
    }
  }

  const frequency = (mhz: number | null) => mhz === null ? '—' : `${mhz.toFixed(3)} MHz`;
  const onOff = (value: boolean) => t(value ? 'settings.panel.bclk.on' : 'settings.panel.bclk.off');

  return (
    <Group title={t('settings.panel.bclk.title')}>
      <Row label={t('settings.panel.bclk.status')}>
        <Button disabled={pending} aria-busy={pending} onClick={() => void refresh()}>{t('settings.panel.bclk.refresh')}</Button>
      </Row>
      <div role="status" aria-live="polite">
        {error && <p className={s.muted}>{t(`settings.panel.bclk.states.${error}`, { defaultValue: error })}</p>}
        {status && (
          <>
            <Row label="SiTime"><span className={s.mono}>{frequency(status.sitime_mhz)}</span></Row>
            <Row label="FCH PLL"><span className={s.mono}>{frequency(status.fch_mhz)}</span></Row>
            <Row label={t('settings.panel.bclk.mode')}>
              <span>{status.eclk1 === null ? '—' : status.eclk1 ? 'eCLK1' : 'Auto / eCLK0'}</span>
            </Row>
            <Row label={t('settings.panel.bclk.chip')}><span className={s.mono}>{status.chip_id ?? '—'}</span></Row>
            <Row label={t('settings.panel.bclk.status')}>
              <span>
                {status.busy ? t('settings.panel.bclk.states.busy')
                  : status.state === 'not_divider_mode' ? '—'
                    : t(`settings.panel.bclk.states.${status.state}`, { defaultValue: status.state })}
                {status.age_ms === null ? '' : ` · ${t('settings.panel.bclk.ageMs', { count: status.age_ms })}`}
              </span>
            </Row>
            <Row label={t('settings.panel.bclk.monitoring')}><span>{onOff(status.monitoring)}</span></Row>
            <Row label={t('settings.panel.bclk.armed')}><span>{onOff(status.write_enabled)}</span></Row>
            <Row label={t('settings.panel.bclk.automatic')}><span>{onOff(status.automatic)}</span></Row>
          </>
        )}
      </div>
    </Group>
  );
}
