import { useEffect, useState } from 'react';
import type { LicenseStatusInfo } from '@shared/ipc';
import { call, errorMessage, native } from '../api/client';
import type { Stats } from '../api/types';
import { formatLicenseDate } from '../components/ActivationGate';
import { ComputeCard } from '../components/compute';
import { PageHeader } from '../components/Shell';
import { Button, Card, Field, INPUT, Modal, T1, T2 } from '../components/ui';
import { locale, useT } from '../i18n';
import { formatNumber } from '../lib/format';
import { href } from '../router';
import { DEFAULTABLE_ALGORITHMS, hashingSettings, useApp, type HashingSettings, type Prefs } from '../store/app';

interface AppInfo {
  version: string;
  electron: string;
  chrome: string;
  node: string;
  dataDir: string;
  appLog: string;
  release: { development: boolean; distributor: { name: string; contact: string } | null; sourcePackage: string | null };
}

function Row({ label, children }: { label: string; children: React.ReactNode }) {
  return (
    <div className="grid grid-cols-1 sm:grid-cols-[220px_1fr] gap-xs sm:gap-md py-xs">
      <dt className={`font-label text-label-md ${T2}`}>{label}</dt>
      <dd className={`font-body text-body-md ${T1} break-all`}>{children}</dd>
    </div>
  );
}

export function Settings() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const settings = useApp((s) => s.settings);
  const setSetting = useApp((s) => s.setSetting);
  const prefs = useApp((s) => s.prefs);
  const setPref = useApp((s) => s.setPref);
  const info = useApp((s) => s.engineInfo);
  const status = useApp((s) => s.engineStatus);
  const license = useApp((s) => s.license);
  const toast = useApp((s) => s.toast);
  const [name, setName] = useState(typeof settings.examinerName === 'string' ? settings.examinerName : '');
  const [role, setRole] = useState(typeof settings.examinerRole === 'string' ? settings.examinerRole : '');
  const [app, setApp] = useState<AppInfo | null>(null);
  const [stats, setStats] = useState<Stats | null>(null);
  const [confirmClear, setConfirmClear] = useState(false);
  const [confirmDeactivate, setConfirmDeactivate] = useState(false);

  useEffect(() => {
    setName(typeof settings.examinerName === 'string' ? settings.examinerName : '');
    setRole(typeof settings.examinerRole === 'string' ? settings.examinerRole : '');
  }, [settings.examinerName, settings.examinerRole]);
  useEffect(() => {
    void native<AppInfo>('app.info').then(setApp);
    void call<Stats>('db.stats', { sinceUtc: 0 }).then(setStats).catch(() => undefined);
  }, []);

  const saveExaminer = async () => {
    try {
      await setSetting('examinerName', name.trim());
      await setSetting('examinerRole', role.trim());
      toast('success', t('settings.saved', 'Saved'));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const clearCache = async () => {
    try {
      const r = await call<{ removed: number }>('cache.clear');
      toast('success', t('settings.cacheCleared', 'Removed {n} cache entries', { n: formatNumber(r.removed, loc) }));
      setStats(await call<Stats>('db.stats', { sinceUtc: 0 }));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const openLicense = async (doc: 'eula' | 'thirdParty' | 'sourceOffer') => {
    try {
      await native('shell.openLicense', { doc });
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const replaceLicense = async () => {
    try {
      const next = await native<LicenseStatusInfo | null>('license.importFile');
      if (!next) return;
      useApp.setState({ license: next });
      if (next.ok) toast('success', t('lic.activated', 'License activated. Welcome to HashVault.'));
      else toast('error', next.message);
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const deactivateLicense = async () => {
    try {
      const next = await native<LicenseStatusInfo>('license.clear');
      useApp.setState({ license: next });
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const hashing = hashingSettings(settings);
  const setHashing = async (change: Partial<HashingSettings>) => {
    // Shown at once, so quick clicks build on each other; put back if the engine refuses it.
    const before = useApp.getState().settings;
    const value = { ...hashingSettings(before), ...change };
    useApp.setState({ settings: { ...before, hashing: value } });
    try {
      await setSetting('hashing', value);
    } catch (e) {
      useApp.setState({ settings: { ...useApp.getState().settings, hashing: before.hashing } });
      toast('error', errorMessage(e));
    }
  };
  const toggleDefault = (key: string) => {
    const next = hashing.algorithms.includes(key) ? hashing.algorithms.filter((k) => k !== key) : [...hashing.algorithms, key];
    if (!next.length) return toast('error', t('settings.keepOneAlgo', 'Keep at least one default algorithm.'));
    void setHashing({ algorithms: next });
  };
  const dirty = name.trim() !== (settings.examinerName ?? '') || role.trim() !== (settings.examinerRole ?? '');

  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.settings', 'Settings') }]}
        title={t('settings.title', 'Settings')} />
      <div className="grid grid-cols-1 xl:grid-cols-2 gap-lg">
        <Card label={t('lic.cardTitle', 'License & hardware binding')} className="xl:col-span-2">
          <h2 className={`font-title text-title-lg ${T1}`}>{t('lic.cardTitle', 'License & hardware binding')}</h2>
          <dl>
            <Row label={t('lic.licenseId', 'License ID')}>{license?.license?.licenseId ?? '—'}</Row>
            <Row label={t('lic.customer', 'Licensed to')}>
              {license?.license?.customer ?? '—'}
              {license?.license?.organization ? ` (${license.license.organization})` : ''}
              {license?.license?.email ? ` — ${license.license.email}` : ''}
            </Row>
            <Row label={t('lic.plan', 'Plan')}>{license?.license?.plan ?? '—'}</Row>
            <Row label={t('lic.features', 'Enabled features')}>
              {license?.license?.features?.includes('*')
                ? t('lic.allFeatures', 'All features')
                : (license?.license?.features?.join(', ') || '—')}
            </Row>
            <Row label={t('lic.startDate', 'Start date')}>{formatLicenseDate(license?.license?.notBefore ?? license?.license?.issuedAt ?? null, prefs.lang)}</Row>
            <Row label={t('lic.validity', 'Valid until')}>
              {license?.license?.expiresAt
                ? t('lic.validUntilDays', '{date} ({days} days remaining)', {
                  date: formatLicenseDate(license.license.expiresAt, prefs.lang),
                  days: license.license.remainingDays ?? 0,
                })
                : t('lic.perpetual', 'Perpetual')}
            </Row>
            <Row label={t('lic.hwLock', 'Hardware lock')}>
              {t('lic.hwSummary', 'System SSD + {n} physical adapter(s) verified', { n: license?.macCount ?? 0 })}
            </Row>
            <Row label={t('lic.machineId', 'Machine ID')}><code>{license?.machineId ?? '—'}</code></Row>
          </dl>
          <div className="flex flex-wrap gap-sm">
            <Button icon="upload_file" onClick={() => void replaceLicense()}>{t('lic.replace', 'Replace license (.lic)…')}</Button>
            {license?.machineId && (
              <Button icon="content_copy" onClick={() => void native('clipboard.write', { text: license.machineId }).then(() => toast('success', t('lic.idCopied', 'Machine ID copied.')))}>
                {t('lic.copyId', 'Copy ID')}
              </Button>
            )}
            <Button kind="danger" icon="lock_reset" onClick={() => setConfirmDeactivate(true)}>{t('lic.deactivate', 'Remove license')}</Button>
          </div>
        </Card>

        <Card label={t('settings.examiner', 'Examiner')}>
          <h2 className={`font-title text-title-lg ${T1}`}>{t('settings.examiner', 'Examiner')}</h2>
          <p className={`font-body text-label-md ${T2}`}>{t('settings.examinerHint', 'Recorded as the actor in the audit log and printed on reports. If empty, the Windows account name ({user}) is used.', { user: info?.windowsUser ?? '—' })}</p>
          <Field label={t('settings.name', 'Name')} htmlFor="ex-name"><input id="ex-name" className={INPUT} maxLength={120} value={name} onChange={(e) => setName(e.target.value)} /></Field>
          <Field label={t('settings.role', 'Role / badge number')} htmlFor="ex-role"><input id="ex-role" className={INPUT} maxLength={120} value={role} onChange={(e) => setRole(e.target.value)} /></Field>
          <div><Button kind="primary" icon="save" disabled={!dirty} onClick={() => void saveExaminer()}>{t('common.save', 'Save')}</Button></div>
        </Card>

        <Card label={t('settings.appearance', 'Appearance & language')}>
          <h2 className={`font-title text-title-lg ${T1}`}>{t('settings.appearance', 'Appearance & language')}</h2>
          <Field label={t('shell.theme', 'Color theme')} htmlFor="st-theme">
            <select id="st-theme" className={INPUT} value={prefs.theme} onChange={(e) => setPref('theme', e.target.value as Prefs['theme'])}>
              <option value="light">{t('shell.light', 'Light')}</option>
              <option value="dark">{t('shell.dark', 'Dark')}</option>
              <option value="hc">{t('shell.hc', 'High Contrast')}</option>
            </select>
          </Field>
          <Field label={t('shell.textSize', 'Text size')} htmlFor="st-scale">
            <select id="st-scale" className={INPUT} value={String(prefs.scale)} onChange={(e) => setPref('scale', Number(e.target.value))}>
              {[1, 1.25, 1.5, 1.75].map((v) => <option key={v} value={v}>{Math.round(v * 100)}%</option>)}
            </select>
          </Field>
          <Field label={t('shell.language', 'Language')} htmlFor="st-lang">
            <select id="st-lang" className={INPUT} value={prefs.lang} onChange={(e) => setPref('lang', e.target.value as Prefs['lang'])}>
              <option value="en">English</option>
              <option value="hi">हिन्दी</option>
            </select>
          </Field>
          <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}>
            <input type="checkbox" className="text-primary" checked={prefs.expertTerms} onChange={(e) => setPref('expertTerms', e.target.checked)} />
            {t('settings.expertTerms', 'Show expert algorithm names (e.g. “SHA-256 (256-bit)” instead of plain descriptions)')}
          </label>
          <div><Button icon="restart_alt" onClick={() => setPref('tourSeen', false)}>{t('settings.showTour', 'Show the welcome tour again')}</Button></div>
        </Card>

        <Card label={t('settings.hashing', 'Hashing & reports')}>
          <h2 className={`font-title text-title-lg ${T1}`}>{t('settings.hashing', 'Hashing & reports')}</h2>
          <fieldset className="flex flex-col gap-xs">
            <legend className={`font-label text-label-md ${T1} mb-xs`}>{t('settings.defaultAlgos', 'Default hashing algorithms')}</legend>
            <div className="flex flex-wrap gap-md">
              {DEFAULTABLE_ALGORITHMS.map(([key, name]) => (
                <label key={key} className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}>
                  <input type="checkbox" className="text-primary" checked={hashing.algorithms.includes(key)} onChange={() => toggleDefault(key)} />
                  {name}
                </label>
              ))}
            </div>
            <p className={`font-body text-label-sm ${T2}`}>{t('settings.defaultAlgosHint', 'These are selected when you open New Hash Job or File Tools. SHA-256, SHA-512 and MD5 until you change them.')}</p>
          </fieldset>
          <label className={`flex items-start gap-sm font-label text-label-md ${T1}`}>
            <input type="checkbox" className="mt-1 text-primary" checked={hashing.allowMerkle} onChange={(e) => void setHashing({ allowMerkle: e.target.checked })} />
            <span>{t('settings.allowMerkle', 'Allow Merkle root calculation')}
              <span className={`block font-body text-label-sm ${T2}`}>{t('settings.allowMerkleHint', 'Off: no Merkle root is calculated anywhere. On: the Merkle tree tool and block hashing can be used, and File Tools reports include a folder master hash.')}</span></span>
          </label>
          <label className={`flex items-start gap-sm font-label text-label-md ${T1}`}>
            <input type="checkbox" className="mt-1 text-primary" checked={hashing.reportMetadata} onChange={(e) => void setHashing({ reportMetadata: e.target.checked })} />
            <span>{t('settings.reportMetadata', 'Add file metadata to reports')}
              <span className={`block font-body text-label-sm ${T2}`}>{t('settings.reportMetadataHint', 'Size, created and modified times, owner, location, GPS, camera, author and whatever else each file stores.')}</span></span>
          </label>
        </Card>

        <ComputeCard info={info} />

        <Card label={t('settings.storage', 'Storage')}>
          <h2 className={`font-title text-title-lg ${T1}`}>{t('settings.storage', 'Storage')}</h2>
          <dl>
            <Row label={t('settings.dataDir', 'Data folder')}>{info?.dataDir ?? app?.dataDir ?? '—'}</Row>
            <Row label={t('settings.records', 'Digest records')}>{formatNumber(stats?.digestRecords, loc)}</Row>
            <Row label={t('settings.cache', 'Hash cache entries')}>{formatNumber(stats?.cacheEntries, loc)}</Row>
          </dl>
          <p className={`font-body text-label-md ${T2}`}>{t('settings.cacheHint', 'The cache lets unchanged files (same path, size and modification time) be skipped when re-hashed. Clearing it does not affect any recorded results.')}</p>
          <div className="flex flex-wrap gap-sm">
            <Button icon="delete_sweep" disabled={!stats?.cacheEntries} onClick={() => setConfirmClear(true)}>{t('settings.clearCache', 'Clear cache')}</Button>
            {info?.dataDir && <Button icon="folder_open" onClick={() => void native('shell.showItem', { path: info.dataDir })}>{t('settings.openData', 'Show data folder')}</Button>}
          </div>
        </Card>

        <Card label={t('settings.about', 'About & diagnostics')} className="xl:col-span-2">
          <h2 className={`font-title text-title-lg ${T1}`}>{t('settings.about', 'About & diagnostics')}</h2>
          <dl>
            <Row label="HashVault">{app?.version ?? '—'}</Row>
            <Row label={t('settings.engine', 'Hashing engine')}>{info ? `${info.version} (protocol ${info.protocolVersion}, PID ${info.pid})` : status.message ?? status.state}</Row>
            {info?.libraries.map((l) => <Row key={l.name} label={l.name}>{l.version}</Row>)}
            <Row label="Electron / Chromium / Node">{app ? `${app.electron} / ${app.chrome} / ${app.node}` : '—'}</Row>
            <Row label={t('settings.network', 'Network')}>{t('settings.networkText', 'None. HashVault makes no network connections; the window blocks all outgoing requests.')}</Row>
            <Row label={t('settings.distributor', 'Distributor')}>
              {app?.release.distributor
                ? <>{app.release.distributor.name}<br /><span className="whitespace-pre-line">{app.release.distributor.contact}</span></>
                : t('settings.devBuild', 'Development build, not for distribution')}
            </Row>
            <Row label={t('settings.logs', 'Log files')}>{app?.appLog ?? '—'}{info?.logFile ? <><br />{info.logFile}</> : null}</Row>
          </dl>
          <div className="flex flex-wrap gap-sm">
            <Button icon="description" onClick={() => void native('shell.openLogs')}>{t('engine.openLogs', 'Open log folder')}</Button>
            <Button icon="gavel" onClick={() => void openLicense('eula')}>{t('settings.eula', 'Licence terms')}</Button>
            <Button icon="article" onClick={() => void openLicense('thirdParty')}>{t('settings.thirdParty', 'Third-party notices')}</Button>
            <Button icon="code" onClick={() => void openLicense('sourceOffer')}>{t('settings.sourceOffer', 'LGPL source code')}</Button>
            <Button icon="restart_alt" kind="danger" onClick={() => void native('engine.restart')}>{t('engine.restart', 'Restart engine')}</Button>
          </div>
        </Card>
      </div>
      {confirmClear && (
        <Modal title={t('settings.clearTitle', 'Clear the hash cache?')} onClose={() => setConfirmClear(false)}
          footer={<>
            <Button kind="ghost" onClick={() => setConfirmClear(false)}>{t('common.cancel', 'Cancel')}</Button>
            <Button kind="danger" icon="delete_sweep" onClick={() => { setConfirmClear(false); void clearCache(); }}>{t('settings.clearCache', 'Clear cache')}</Button>
          </>}>
          <p className={`font-body text-body-md ${T2}`}>{t('settings.clearText', 'The next hash of each file will read it in full again. Recorded results and the audit log are kept.')}</p>
        </Modal>
      )}
      {confirmDeactivate && (
        <Modal title={t('lic.deactivateTitle', 'Remove the active license?')} onClose={() => setConfirmDeactivate(false)}
          footer={<>
            <Button kind="ghost" onClick={() => setConfirmDeactivate(false)}>{t('common.cancel', 'Cancel')}</Button>
            <Button kind="danger" icon="lock_reset" onClick={() => { setConfirmDeactivate(false); void deactivateLicense(); }}>{t('lic.deactivate', 'Remove license')}</Button>
          </>}>
          <p className={`font-body text-body-md ${T2}`}>{t('lic.deactivateText', 'HashVault will immediately lock until a valid license file is imported again.')}</p>
        </Modal>
      )}
    </>
  );
}
