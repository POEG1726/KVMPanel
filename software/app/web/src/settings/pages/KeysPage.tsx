import { useTranslation } from 'react-i18next';
import type { components } from '../../api/schema';
import { Select } from '../../ui';
import { Group, Row } from '../fields';
import { useConfigSection } from '../useConfigSection';
import s from '../settings.module.css';

type Action = components['schemas']['KeyShortcutAction'];
const ACTIONS: readonly Action[] = ['none', 'toggle_settings', 'toggle_screen', 'cycle_brightness', 'pause_kvm', 'stop_mcp'];

/** `config.keys`: what the up + down chord on the case keys does when tapped or held for 2 s. */
export function KeysPage() {
  const { t } = useTranslation();
  const { value, patch } = useConfigSection('keys');
  if (!value) return null;
  const options = ACTIONS.map((a) => ({ value: a, label: t(`settings.keys.action.${a}`) }));
  return (
    <Group>
      <Row label={t('settings.keys.chordTap')}>
        <Select label={t('settings.keys.chordTap')} value={value.chord_tap} options={options} onChange={(chord_tap) => void patch({ chord_tap })} />
      </Row>
      <Row label={t('settings.keys.chordHold')}>
        <Select label={t('settings.keys.chordHold')} value={value.chord_hold} options={options} onChange={(chord_hold) => void patch({ chord_hold })} />
      </Row>
      <p className={s.muted}>{t('settings.keys.note')}</p>
    </Group>
  );
}
