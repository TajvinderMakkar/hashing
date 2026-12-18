// Hardware-bound Ed25519 license verification, time-period enforcement, and activation helpers.
import { verify } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { canonicalJson, LICENSE_SIGN_PREFIX } from './canonical';
import { checkClock } from './clockguard';
import {
  captureSnapshot,
  displayMachineId,
  hasNativeFeature,
  openLocalStorage,
  openPortableEnvelope,
  sealLocalStorage,
  strictHardwareCheck,
  type HardwareSnapshot,
} from './hwid';
import { VENDOR_PUBLIC_KEY } from './pubkey';
import { checkRevocation } from './revocation';

export const PRODUCT_NAME = 'HashVault';

export interface LicensePayload {
  v: 1;
  product: 'HashVault';
  licenseId: string;
  customer: string;
  email?: string;
  organization?: string;
  plan: string;
  issuedAt: string;
  notBefore?: string;
  expiresAt: string | null;
  validityDays: number | null;
  maxMajor: number;
  features: string[];
  hwid: string;
  ssdH: string;
  macH: string[];
  epoch: number;
}

export interface LicenseFile {
  payload: LicensePayload;
  sig: string;
}

export type LicenseErrorCode =
  | 'NO_LICENSE'
  | 'CORRUPT'
  | 'BAD_SIGNATURE'
  | 'WRONG_PRODUCT'
  | 'NOT_YET_VALID'
  | 'EXPIRED'
  | 'UPGRADE'
  | 'REVOKED'
  | 'REVOCATION_CORRUPT'
  | 'CLOCK_TAMPERED'
  | 'SSD_CHANGED'
  | 'MAC_CHANGED'
  | 'NATIVE_MISSING'
  | 'FEATURE_LOCKED';

export interface LicenseDetails {
  licenseId: string;
  customer: string;
  email?: string;
  organization?: string;
  plan: string;
  issuedAt: string;
  notBefore: string;
  expiresAt: string | null;
  validityDays: number | null;
  remainingDays: number | null;
  maxMajor: number;
  features: string[];
}

export interface LicenseStatus {
  ok: boolean;
  code: 'OK' | LicenseErrorCode;
  message: string;
  machineId: string;
  ssdPresent: boolean;
  macCount: number;
  license?: LicenseDetails;
}

export interface GuardOptions {
  dataDir: string;
  appVersion: string;
  requiredFeature?: string;
  nowMs?: number;
  revocationsPath?: string;
}

const MESSAGES: Record<LicenseErrorCode, string> = {
  NO_LICENSE: 'No valid HashVault license is installed on this computer.',
  CORRUPT: 'The license file is corrupted or unreadable.',
  BAD_SIGNATURE: 'License signature verification failed. The license file may have been modified.',
  WRONG_PRODUCT: 'This license was issued for a different product.',
  NOT_YET_VALID: 'This license is not active yet.',
  EXPIRED: 'Your software license has expired. Please contact our support team to renew your license.',
  UPGRADE: 'This license does not cover the installed major version of HashVault.',
  REVOKED: 'This license has been revoked by the vendor.',
  REVOCATION_CORRUPT: 'The bundled revocation list could not be verified.',
  CLOCK_TAMPERED: 'System clock rollback detected. Restore accurate date and time to continue.',
  SSD_CHANGED: 'System SSD mismatch detected. This license is bound to a different storage drive.',
  MAC_CHANGED: 'Network adapter (MAC) mismatch detected. Reconnect your licensed LAN/Wi-Fi adapter or request re-activation.',
  NATIVE_MISSING: 'Native hardware verification module could not be loaded.',
  FEATURE_LOCKED: 'This feature is not included in your active license plan.',
};

export function licenseFilePath(dataDir: string): string {
  return join(dataDir, 'license.lic');
}

function localRevokedFile(dataDir: string): string {
  return join(dataDir, '.revoked_ids');
}

export function isLocallyRevoked(dataDir: string, licenseId: string): boolean {
  try {
    const ids = JSON.parse(readFileSync(localRevokedFile(dataDir), 'utf8')) as string[];
    return Array.isArray(ids) && ids.includes(licenseId);
  } catch {
    return false;
  }
}

export function markLocallyRevoked(dataDir: string, licenseId: string): void {
  let ids: string[] = [];
  try {
    const prev = JSON.parse(readFileSync(localRevokedFile(dataDir), 'utf8')) as string[];
    if (Array.isArray(prev)) ids = prev;
  } catch {
    /* ignore */
  }
  if (!ids.includes(licenseId)) ids.push(licenseId);
  mkdirSync(dataDir, { recursive: true });
  writeFileSync(localRevokedFile(dataDir), JSON.stringify(ids), 'utf8');
}

function findExistingLicensePath(dataDir: string): string | null {
  const local = licenseFilePath(dataDir);
  if (existsSync(local)) return local;
  if (!process.env.HV_DATA_DIR && process.env.ProgramData) {
    const shared = join(process.env.ProgramData, 'HashVault', 'license.lic');
    if (existsSync(shared)) return shared;
  }
  return null;
}

export function verifyLicenseSignature(lic: unknown): lic is LicenseFile {
  if (!lic || typeof lic !== 'object') return false;
  const obj = lic as Partial<LicenseFile>;
  if (!obj.payload || typeof obj.payload !== 'object' || typeof obj.sig !== 'string' || !obj.sig) return false;
  try {
    const msg = LICENSE_SIGN_PREFIX + canonicalJson(obj.payload);
    return verify(null, Buffer.from(msg, 'utf8'), VENDOR_PUBLIC_KEY, Buffer.from(obj.sig, 'base64'));
  } catch {
    return false;
  }
}

function unwrapLicenseJson(obj: unknown, allowLocal: boolean): LicenseFile | null {
  if (!obj || typeof obj !== 'object') return null;
  const rec = obj as Record<string, unknown>;
  if (
    rec.v === 2 &&
    typeof rec.iv === 'string' &&
    typeof rec.tag === 'string' &&
    typeof rec.ct === 'string'
  ) {
    try {
      let plain: string | null = null;
      if (allowLocal && rec.scope === 'local') {
        plain = openLocalStorage(rec.iv, rec.tag, rec.ct);
      } else if (rec.alg === 'aes-256-gcm+ed25519') {
        plain = openPortableEnvelope(rec.iv, rec.tag, rec.ct);
      }
      if (!plain) return null;
      return JSON.parse(plain) as LicenseFile;
    } catch {
      return null;
    }
  }
  if (rec.payload && rec.sig) return obj as LicenseFile;
  return null;
}

function parseLicenseText(raw: string, allowLocal = false): LicenseFile | null {
  const trimmed = raw.trim();
  if (!trimmed) return null;
  try {
    let parsed: unknown;
    if (trimmed.startsWith('HVLIC1:') || trimmed.startsWith('HVLIC2:')) {
      const json = Buffer.from(trimmed.slice(7).replace(/\s+/g, ''), 'base64').toString('utf8');
      parsed = JSON.parse(json);
    } else {
      parsed = JSON.parse(trimmed);
    }
    return unwrapLicenseJson(parsed, allowLocal);
  } catch {
    return null;
  }
}

function majorVersion(version: string): number {
  const n = Number(String(version).split('.')[0]);
  return Number.isFinite(n) ? n : 0;
}

function buildDetails(p: LicensePayload, nowMs: number): LicenseDetails {
  let remainingDays: number | null = null;
  if (p.expiresAt) {
    const expMs = Date.parse(p.expiresAt);
    remainingDays = Number.isFinite(expMs) ? Math.max(0, Math.ceil((expMs - nowMs) / 86_400_000)) : 0;
  }
  return {
    licenseId: p.licenseId,
    customer: p.customer,
    ...(p.email ? { email: p.email } : {}),
    ...(p.organization ? { organization: p.organization } : {}),
    plan: p.plan,
    issuedAt: p.issuedAt,
    notBefore: p.notBefore || p.issuedAt,
    expiresAt: p.expiresAt,
    validityDays: p.validityDays ?? null,
    remainingDays,
    maxMajor: p.maxMajor,
    features: Array.isArray(p.features) ? p.features : [],
  };
}

function safeSnapshot(): { snap: HardwareSnapshot | null; machineId: string } {
  try {
    const snap = captureSnapshot();
    return { snap, machineId: displayMachineId(snap.hwid) };
  } catch {
    return { snap: null, machineId: 'HV-UNAVAILABLE' };
  }
}

export function validateLicenseObject(lic: unknown, opts: GuardOptions): LicenseStatus {
  const { snap, machineId } = safeSnapshot();
  if (!snap) {
    return { ok: false, code: 'NATIVE_MISSING', message: MESSAGES.NATIVE_MISSING, machineId, ssdPresent: false, macCount: 0 };
  }
  const failStatus = (code: LicenseErrorCode, details?: LicenseDetails): LicenseStatus => ({
    ok: false,
    code,
    message: MESSAGES[code],
    machineId,
    ssdPresent: snap.ssdPresent,
    macCount: snap.macCount,
    license: details,
  });

  const unwrapped = unwrapLicenseJson(lic, false);
  if (!unwrapped) return failStatus('CORRUPT');
  if (!verifyLicenseSignature(unwrapped)) return failStatus('BAD_SIGNATURE');

  const p = unwrapped.payload;
  const nowMs = opts.nowMs ?? Date.now();
  const details = buildDetails(p, nowMs);

  if (p.product !== PRODUCT_NAME) return failStatus('WRONG_PRODUCT', details);
  if (typeof p.licenseId !== 'string' || !p.licenseId.trim()) return failStatus('CORRUPT', details);
  if (typeof p.maxMajor === 'number' && majorVersion(opts.appVersion) > p.maxMajor) {
    return failStatus('UPGRADE', details);
  }

  const rev = checkRevocation(p.licenseId, p.epoch ?? 0, opts.revocationsPath);
  if (!rev.ok) return failStatus(rev.code ?? 'REVOKED', details);
  if (isLocallyRevoked(opts.dataDir, p.licenseId)) return failStatus('REVOKED', details);

  const clk = checkClock(opts.dataDir, p.issuedAt, nowMs);
  if (!clk.ok) return failStatus('CLOCK_TAMPERED', details);

  if (p.notBefore) {
    const nb = Date.parse(p.notBefore);
    if (!Number.isFinite(nb)) return failStatus('CORRUPT', details);
    if (nowMs + 5 * 60_000 < nb) return failStatus('NOT_YET_VALID', details);
  }

  if (p.expiresAt !== null && p.expiresAt !== undefined) {
    const exp = Date.parse(p.expiresAt);
    if (!Number.isFinite(exp)) return failStatus('CORRUPT', details);
    if (nowMs > exp) return failStatus('EXPIRED', details);
  }

  if (typeof p.ssdH !== 'string' || !Array.isArray(p.macH) || typeof p.hwid !== 'string') {
    return failStatus('CORRUPT', details);
  }

  const hw = strictHardwareCheck(p.ssdH, p.macH, p.hwid);
  if (!hw.ok) {
    const code: LicenseErrorCode = hw.code === 'OK' ? 'CORRUPT' : hw.code;
    return failStatus(code, details);
  }

  if (opts.requiredFeature && !hasNativeFeature(details.features, opts.requiredFeature)) {
    return failStatus('FEATURE_LOCKED', details);
  }

  return {
    ok: true,
    code: 'OK',
    message: 'License active.',
    machineId,
    ssdPresent: snap.ssdPresent,
    macCount: snap.macCount,
    license: details,
  };
}

export function guardLicense(opts: GuardOptions): LicenseStatus {
  const file = findExistingLicensePath(opts.dataDir);
  if (!file) {
    const { snap, machineId } = safeSnapshot();
    if (!snap) {
      return { ok: false, code: 'NATIVE_MISSING', message: MESSAGES.NATIVE_MISSING, machineId, ssdPresent: false, macCount: 0 };
    }
    return {
      ok: false,
      code: 'NO_LICENSE',
      message: MESSAGES.NO_LICENSE,
      machineId,
      ssdPresent: snap.ssdPresent,
      macCount: snap.macCount,
    };
  }

  let parsed: LicenseFile | null = null;
  try {
    parsed = parseLicenseText(readFileSync(file, 'utf8'), true);
  } catch {
    parsed = null;
  }
  if (!parsed) {
    const { snap, machineId } = safeSnapshot();
    return {
      ok: false,
      code: 'CORRUPT',
      message: MESSAGES.CORRUPT,
      machineId,
      ssdPresent: snap?.ssdPresent ?? false,
      macCount: snap?.macCount ?? 0,
    };
  }

  return validateLicenseObject(parsed, opts);
}

export function activateFromText(rawText: string, opts: GuardOptions): LicenseStatus {
  const parsed = parseLicenseText(rawText, false);
  if (!parsed) {
    const { snap, machineId } = safeSnapshot();
    return {
      ok: false,
      code: 'CORRUPT',
      message: MESSAGES.CORRUPT,
      machineId,
      ssdPresent: snap?.ssdPresent ?? false,
      macCount: snap?.macCount ?? 0,
    };
  }

  const check = validateLicenseObject(parsed, opts);
  if (!check.ok) return check;

  const target = licenseFilePath(opts.dataDir);
  mkdirSync(dirname(target), { recursive: true });
  // Store locally sealed with AES-256-GCM bound to this computer's hardware (OS SSD).
  const sealed = sealLocalStorage(JSON.stringify(parsed));
  const diskObj = sealed ? { v: 2, scope: 'local', ...sealed } : parsed;
  writeFileSync(target, JSON.stringify(diskObj, null, 2) + '\n', 'utf8');
  return check;
}

export function removeInstalledLicense(dataDir: string): void {
  const target = licenseFilePath(dataDir);
  if (existsSync(target)) rmSync(target, { force: true });
}

export interface ActivationRequestInfo {
  displayId: string;
  ssdPresent: boolean;
  macCount: number;
  requestBlob: string;
}

export function createActivationRequest(appVersion: string): ActivationRequestInfo {
  const snap = captureSnapshot();
  if (!snap.ssdPresent) {
    throw new Error('Could not read the system SSD serial number.');
  }
  if (snap.macCount === 0) {
    throw new Error('No physical Ethernet or Wi-Fi adapter was detected on this computer.');
  }
  const displayId = displayMachineId(snap.hwid);
  const payload = {
    v: 1,
    product: PRODUCT_NAME,
    displayId,
    hwid: snap.hwid,
    ssdH: snap.ssdH,
    macH: snap.macH,
    ssdPresent: snap.ssdPresent,
    macCount: snap.macCount,
    appVersion,
    createdAt: new Date().toISOString(),
  };
  const requestBlob = 'HVREQ1:' + Buffer.from(JSON.stringify(payload), 'utf8').toString('base64');
  return {
    displayId,
    ssdPresent: snap.ssdPresent,
    macCount: snap.macCount,
    requestBlob,
  };
}
