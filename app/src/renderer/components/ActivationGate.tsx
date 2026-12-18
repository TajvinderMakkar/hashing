// Activation gate: shown whenever HashVault lacks a valid hardware-bound, unexpired license.
import { useEffect, useState } from 'react';
import type { ActivationRequestInfo, LicenseCode, LicenseStatusInfo } from '@shared/ipc';
import { errorMessage, native } from '../api/client';
import { locale, useT, type T } from '../i18n';
import { useApp, type Prefs } from '../store/app';
import { BO, Button, Card, FV, Icon, Modal, SUBTLE, T1, T2, Toasts } from './ui';

const SELECT = `min-h-[40px] rounded bg-light-surface dark:bg-dark-surface border ${BO} font-label text-label-md ${T1} px-sm ${FV}`;

function reasonText(t: T, code: LicenseCode, fallback: string): string {
  switch (code) {
    case 'NO_LICENSE':
      return t('lic.err.noLicense', 'No valid HashVault license is installed on this computer.');
    case 'CORRUPT':
      return t('lic.err.corrupt', 'The license file is corrupted or unreadable.');
    case 'BAD_SIGNATURE':
      return t('lic.err.badSig', 'License signature verification failed. The license file may have been modified.');
    case 'WRONG_PRODUCT':
      return t('lic.err.wrongProduct', 'This license was issued for a different product.');
    case 'NOT_YET_VALID':
      return t('lic.err.notYetValid', 'This license is not active yet.');
    case 'EXPIRED':
      return t('lic.err.expired', 'Your software license has expired. Please contact our support team to renew your license.');
    case 'UPGRADE':
      return t('lic.err.upgrade', 'This license does not cover this version of HashVault.');
    case 'REVOKED':
      return t('lic.err.revoked', 'This license has been revoked by the vendor.');
    case 'REVOCATION_CORRUPT':
      return t('lic.err.revCorrupt', 'The bundled revocation list could not be verified.');
    case 'CLOCK_TAMPERED':
      return t('lic.err.clock', 'System clock rollback detected. Restore accurate date and time to continue.');
    case 'SSD_CHANGED':
      return t('lic.err.ssd', 'System SSD mismatch detected. This license is bound to a different storage drive.');
    case 'MAC_CHANGED':
      return t('lic.err.mac', 'Network adapter (MAC) mismatch detected. Reconnect your licensed LAN or Wi-Fi adapter, or request a new license.');
    case 'NATIVE_MISSING':
      return t('lic.err.native', 'Native hardware verification module could not be loaded.');
    case 'FEATURE_LOCKED':
      return t('lic.err.feature', 'This feature is not included in your license plan.');
    default:
      return fallback;
  }
}

export function formatLicenseDate(iso: string | null, lang: 'en' | 'hi'): string {
  if (!iso) return '—';
  const ms = Date.parse(iso);
  if (!Number.isFinite(ms)) return iso;
  return new Date(ms).toLocaleDateString(locale(lang), { year: 'numeric', month: 'short', day: 'numeric' });
}

export function ActivationGate({ status }: { status: LicenseStatusInfo }) {
  const t = useT();
  const prefs = useApp((s) => s.prefs);
  const setPref = useApp((s) => s.setPref);
  const toast = useApp((s) => s.toast);
  const [req, setReq] = useState<ActivationRequestInfo | null>(null);
  const [reqErr, setReqErr] = useState<string>('');
  const [licKey, setLicKey] = useState('');
  const [keyErr, setKeyErr] = useState('');
  const [licText, setLicText] = useState('');
  const [busy, setBusy] = useState(false);
  const [importErr, setImportErr] = useState('');
  const [showOffline, setShowOffline] = useState(false);
  const [expiredPopupOpen, setExpiredPopupOpen] = useState(status.code === 'EXPIRED');

  useEffect(() => {
    if (status.code === 'EXPIRED') setExpiredPopupOpen(true);
  }, [status.code]);

  const loadRequest = async () => {
    setReqErr('');
    try {
      const r = await native<ActivationRequestInfo>('license.request');
      setReq(r);
    } catch (e) {
      setReqErr(errorMessage(e));
    }
  };

  useEffect(() => {
    void loadRequest();
  }, [status.code]);

  const applyStatus = (next: LicenseStatusInfo | null) => {
    if (!next) return;
    useApp.setState({ license: next });
    if (next.ok) {
      setImportErr('');
      toast('success', t('lic.activated', 'License activated. Welcome to HashVault.'));
    } else {
      setImportErr(reasonText(t, next.code, next.message));
    }
  };

  const copyRequest = async () => {
    if (!req) return;
    await native('clipboard.write', { text: req.requestBlob });
    toast('success', t('lic.reqCopied', 'Activation request copied to clipboard.'));
  };

  const copyMachineId = async () => {
    await native('clipboard.write', { text: status.machineId });
    toast('success', t('lic.idCopied', 'Machine ID copied.'));
  };

  const saveRequest = async () => {
    try {
      const res = await native<{ path: string } | null>('license.exportRequest');
      if (res) toast('success', t('lic.reqSaved', 'Saved activation request to {path}', { path: res.path }));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };

  const importFile = async () => {
    setBusy(true);
    setImportErr('');
    try {
      const res = await native<LicenseStatusInfo | null>('license.importFile');
      applyStatus(res);
    } catch (e) {
      setImportErr(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };

  const importText = async () => {
    if (!licText.trim()) return;
    setBusy(true);
    setImportErr('');
    try {
      const res = await native<LicenseStatusInfo>('license.importText', { text: licText });
      applyStatus(res);
    } catch (e) {
      setImportErr(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };

  const activateOnlineKey = async () => {
    const k = licKey.trim();
    if (!k) return;
    setBusy(true);
    setKeyErr('');
    try {
      const res = await native<LicenseStatusInfo>('license.activateKey', { key: k });
      if (res.ok) {
        useApp.setState({ license: res });
        toast('success', t('lic.activated', 'License activated. Welcome to HashVault.'));
      } else {
        setKeyErr(reasonText(t, res.code, res.message));
      }
    } catch (e) {
      setKeyErr(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };

  const refreshCheck = async () => {
    setBusy(true);
    try {
      const res = await native<LicenseStatusInfo>('license.status');
      applyStatus(res);
    } finally {
      setBusy(false);
    }
  };

  return (
    <div className="h-full flex flex-col bg-light-bg dark:bg-dark-bg">
      <header className={`hv-surface bg-light-surface dark:bg-dark-surface border-b ${BO} px-md py-sm flex flex-wrap items-center justify-between gap-sm`}>
        <div className="flex items-center gap-sm">
          <span className="inline-flex items-center justify-center w-9 h-9 rounded bg-primary text-on-primary">
            <Icon name="shield_lock" />
          </span>
          <div className="flex flex-col">
            <span className={`font-headline text-title-lg ${T1} leading-tight`}>{t('brand', 'HashVault')}</span>
            <span className={`font-label text-label-sm ${T2}`}>{t('brand.sub', 'Forensic Integrity Suite')}</span>
          </div>
        </div>
        <div className="flex items-center gap-sm">
          <select aria-label={t('shell.language', 'Language')} value={prefs.lang} onChange={(e) => setPref('lang', e.target.value as Prefs['lang'])} className={SELECT}>
            <option value="en">EN</option>
            <option value="hi">हिन्दी (HI)</option>
          </select>
          <select aria-label={t('shell.theme', 'Color theme')} value={prefs.theme} onChange={(e) => setPref('theme', e.target.value as Prefs['theme'])} className={SELECT}>
            <option value="light">{t('shell.light', 'Light')}</option>
            <option value="dark">{t('shell.dark', 'Dark')}</option>
            <option value="hc">{t('shell.hc', 'High Contrast')}</option>
          </select>
        </div>
      </header>

      <main className="flex-1 overflow-y-auto p-lg">
        <div className="max-w-4xl mx-auto flex flex-col gap-lg">
          <div role="alert" className="hv-surface bg-error-container text-on-error-container border border-error rounded p-md flex flex-wrap items-start justify-between gap-md">
            <div className="flex items-start gap-sm">
              <Icon name="lock" size={24} />
              <div>
                <h1 className="font-headline text-title-lg">{t('lic.gateTitle', 'License Activation Required')}</h1>
                <p className="font-body text-body-md mt-xs">{reasonText(t, status.code, status.message)}</p>
                <p className="font-mono text-label-sm mt-xs opacity-80">{t('lic.reasonCode', 'Status code: {code}', { code: status.code })}</p>
                {status.license && (
                  <p className="font-body text-label-md mt-xs">
                    {t('lic.prevMeta', 'Installed license: {id} ({customer}) — expired/valid until {date}', {
                      id: status.license.licenseId,
                      customer: status.license.customer,
                      date: status.license.expiresAt ? formatLicenseDate(status.license.expiresAt, prefs.lang) : t('lic.perpetual', 'Perpetual'),
                    })}
                  </p>
                )}
              </div>
            </div>
            <Button icon="refresh" disabled={busy} onClick={() => void refreshCheck()}>{t('lic.recheck', 'Re-check')}</Button>
          </div>

          <Card label={t('lic.onlineTitle', 'Activate Online with License Key')}>
            <h2 className={`font-title text-title-lg ${T1}`}>{t('lic.onlineTitle', 'Activate Online with License Key')}</h2>
            <p className={`font-body text-body-md ${T2}`}>
              {t('lic.onlineDesc', 'Enter the license key provided by the vendor. HashVault contacts the license server once to bind this key to your system SSD, physical MAC adapters, and validity period (no evidence files are ever transmitted).')}
            </p>
            <div className="flex flex-wrap items-end gap-sm">
              <div className="flex-1 min-w-[260px] flex flex-col gap-xs">
                <label htmlFor="hv-license-key" className={`font-label text-label-sm ${T2}`}>{t('lic.keyLabel', 'License Key')}</label>
                <input id="hv-license-key" type="text" value={licKey}
                  onChange={(e) => setLicKey(e.target.value)}
                  onKeyDown={(e) => { if (e.key === 'Enter') void activateOnlineKey(); }}
                  placeholder="HVK-XXXX-XXXX-XXXX-XXXX"
                  className={`min-h-[44px] rounded border ${BO} bg-light-surface dark:bg-dark-surface px-sm font-mono text-body-md ${T1} uppercase ${FV}`} />
              </div>
              <Button kind="primary" icon="key" disabled={busy || licKey.trim().length < 4} onClick={() => void activateOnlineKey()}>
                {t('lic.activateKeyBtn', 'Activate with License Key')}
              </Button>
            </div>
            {keyErr && (
              <div role="alert" className="rounded border border-error bg-error-container text-on-error-container p-sm font-body text-label-md">
                {keyErr}
              </div>
            )}
          </Card>

          <div className="flex items-center justify-between flex-wrap gap-sm">
            <Button
              icon={showOffline ? 'expand_less' : 'wifi_off'}
              onClick={() => setShowOffline((v) => !v)}
            >
              {showOffline
                ? t('lic.hideOffline', 'Hide Offline Activation')
                : t('lic.showOffline', 'For Offline / No-Internet PC? Activate with .lic File')}
            </Button>
            <span className={`font-label text-label-sm ${T2}`}>
              {t('lic.machineIdInline', 'Machine ID: {id}', { id: status.machineId })}
            </span>
          </div>

          {showOffline && (
            <>
              <div className="flex flex-col gap-xs pt-xs">
                <h2 className={`font-title text-title-md ${T1}`}>{t('lic.offlineHeading', 'Offline / Air-Gapped Activation (No Internet)')}</h2>
                <p className={`font-body text-label-md ${T2}`}>
                  {t('lic.offlineSub', 'Only needed if this computer has no internet access. Send your Step 1 Machine Request to the vendor so they can export a signed .lic file for you to import in Step 2.')}
                </p>
              </div>

              <div className="grid grid-cols-1 lg:grid-cols-2 gap-lg">
            <Card label={t('lic.step1', 'Step 1: Machine Activation Request')}>
              <h2 className={`font-title text-title-lg ${T1}`}>{t('lic.step1', 'Step 1: Machine Activation Request')}</h2>
              <p className={`font-body text-body-md ${T2}`}>
                {t('lic.step1Desc', 'Each license is cryptographically bound to this computer’s system SSD and physical network adapters (MAC). Send this activation request to the vendor to receive your license file.')}
              </p>

              <div className={`rounded border ${BO} ${SUBTLE} p-sm flex flex-col gap-xs`}>
                <div className="flex items-center justify-between gap-sm">
                  <span className={`font-label text-label-sm ${T2}`}>{t('lic.machineId', 'Machine ID')}</span>
                  <button type="button" onClick={() => void copyMachineId()} className={`font-label text-label-sm text-primary hover:underline ${FV}`}>
                    {t('lic.copyId', 'Copy ID')}
                  </button>
                </div>
                <code data-testid="machine-id" className={`font-mono text-title-md ${T1} select-all`}>{status.machineId}</code>
                <div className={`font-label text-label-sm ${T2} flex flex-wrap gap-md pt-xs border-t ${BO}`}>
                  <span>{status.ssdPresent ? t('lic.ssdOk', 'System SSD: Detected') : t('lic.ssdMissing', 'System SSD: Not detected')}</span>
                  <span>{t('lic.macCount', 'Physical adapters: {n}', { n: status.macCount })}</span>
                </div>
              </div>

              <p className={`font-body text-label-sm ${T2}`}>
                {t('lic.adapterTip', 'Tip: If you use both LAN/dock and Wi-Fi, connect your dock or LAN adapter before copying the request so all physical MACs are included.')}
              </p>

              {reqErr ? (
                <div className="text-error font-body text-label-md">{reqErr}</div>
              ) : (
                <>
                  <label htmlFor="hv-req-blob" className={`font-label text-label-sm ${T2}`}>{t('lic.reqBlobLabel', 'Activation Request Code')}</label>
                  <textarea id="hv-req-blob" readOnly rows={4} value={req?.requestBlob ?? ''}
                    className={`w-full rounded border ${BO} ${SUBTLE} p-sm font-mono text-label-sm ${T1} resize-none`} />
                  <div className="flex flex-wrap gap-sm">
                    <Button kind="primary" icon="content_copy" disabled={!req} onClick={() => void copyRequest()}>
                      {t('lic.copyReq', 'Copy Request')}
                    </Button>
                    <Button icon="download" disabled={!req} onClick={() => void saveRequest()}>
                      {t('lic.saveReq', 'Save .hvreq File')}
                    </Button>
                  </div>
                </>
              )}
            </Card>

            <Card label={t('lic.step2', 'Step 2: Import License')}>
              <h2 className={`font-title text-title-lg ${T1}`}>{t('lic.step2', 'Step 2: Import License')}</h2>
              <p className={`font-body text-body-md ${T2}`}>
                {t('lic.step2Desc', 'Once the vendor sends your signed .lic file (or license token) with your validity period, import it below to unlock HashVault offline.')}
              </p>

              <div className="flex flex-wrap gap-sm">
                <Button kind="primary" icon="upload_file" disabled={busy} onClick={() => void importFile()}>
                  {t('lic.importFile', 'Import .lic File…')}
                </Button>
              </div>

              <div className="flex flex-col gap-xs">
                <label htmlFor="hv-lic-paste" className={`font-label text-label-sm ${T2}`}>
                  {t('lic.pasteLabel', 'Or paste encrypted license JSON / HVLIC2 token')}
                </label>
                <textarea id="hv-lic-paste" rows={5} value={licText} onChange={(e) => setLicText(e.target.value)}
                  placeholder={'{\n  "payload": { ... },\n  "sig": "..."\n}'}
                  className={`w-full rounded border ${BO} bg-light-surface dark:bg-dark-surface p-sm font-mono text-label-sm ${T1}`} />
              </div>

              {importErr && (
                <div role="alert" className="rounded border border-error bg-error-container text-on-error-container p-sm font-body text-label-md">
                  {importErr}
                </div>
              )}

              <div className="flex flex-wrap gap-sm">
                <Button kind="primary" icon="verified" disabled={busy || !licText.trim()} onClick={() => void importText()}>
                  {t('lic.activateBtn', 'Activate License')}
                </Button>
              </div>
            </Card>
          </div>
            </>
          )}
        </div>
      </main>
      {expiredPopupOpen && status.code === 'EXPIRED' && (
        <Modal title={t('lic.expiredPopupTitle', 'Software License Expired')} onClose={() => setExpiredPopupOpen(false)}
          footer={<Button kind="primary" onClick={() => setExpiredPopupOpen(false)}>{t('lic.renewOk', 'Renew / Activate License')}</Button>}>
          <p className={`font-body text-body-md ${T1}`}>
            {t('lic.err.expired', 'Your software license has expired. Please contact our support team to renew your license.')}
          </p>
          {status.license && (
            <div className={`rounded border ${BO} ${SUBTLE} p-sm font-label text-label-sm ${T2} flex flex-col gap-xs`}>
              <span>{t('lic.licenseId', 'License ID')}: <code className="font-mono">{status.license.licenseId}</code></span>
              <span>{t('lic.startDate', 'Start date')}: {formatLicenseDate(status.license.notBefore, prefs.lang)}</span>
              <span>{t('lic.validity', 'Valid until')}: {formatLicenseDate(status.license.expiresAt, prefs.lang)}</span>
            </div>
          )}
        </Modal>
      )}
      <Toasts />
    </div>
  );
}
