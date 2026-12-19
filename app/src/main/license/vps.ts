// Online activation & revocation check against the HashVault VPS License Server.
// Only the main process contacts the VPS for license key activation; user files never leave the PC.
import {
  activateFromText,
  createActivationRequest,
  guardLicense,
  markLocallyRevoked,
  type LicenseStatus,
} from './license';
import { captureSnapshot } from './hwid';

export const DEFAULT_LICENSE_SERVER = 'https://hashintact.tech';

export function licenseServerUrl(): string {
  const resPath = (process as NodeJS.Process & { resourcesPath?: string }).resourcesPath;
  const exe = process.execPath.toLowerCase();
  const packaged = !process.defaultApp && Boolean(resPath) && !exe.endsWith('\\node.exe') && !exe.endsWith('\\electron.exe') && !exe.endsWith('/node') && !exe.endsWith('/electron');
  if (packaged) return DEFAULT_LICENSE_SERVER;
  return (process.env.HV_LICENSE_SERVER || DEFAULT_LICENSE_SERVER).replace(/\/+$/, '');
}

export async function activateWithKey(
  key: string,
  dataDir: string,
  appVersion: string,
): Promise<{ status: LicenseStatus; errorMessage?: string }> {
  const cleanKey = key.trim().toUpperCase();
  if (!cleanKey) {
    throw new Error('Please enter a license key.');
  }
  const req = createActivationRequest(appVersion);
  const url = `${licenseServerUrl()}/api/activate`;

  let res: Response;
  try {
    res = await fetch(url, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ key: cleanKey, requestBlob: req.requestBlob, appVersion }),
      signal: AbortSignal.timeout(12_000),
    });
  } catch (err) {
    const msg = err instanceof Error ? err.message : String(err);
    throw new Error(`Could not reach license server (${licenseServerUrl()}): ${msg}`);
  }

  let body: { ok?: boolean; license?: unknown; message?: string; code?: string } = {};
  try {
    body = (await res.json()) as typeof body;
  } catch {
    throw new Error(`Unexpected response from license server (HTTP ${res.status}).`);
  }

  if (!res.ok || !body.ok || !body.license) {
    throw new Error(body.message || `License activation rejected (HTTP ${res.status}).`);
  }

  const status = activateFromText(JSON.stringify(body.license), { dataDir, appVersion });
  return { status, errorMessage: status.ok ? undefined : status.message };
}

export async function checkOnlineRevocation(dataDir: string, appVersion: string): Promise<LicenseStatus | null> {
  const current = guardLicense({ dataDir, appVersion });
  if (!current.ok || !current.license) return null;

  let hwid = '';
  try {
    hwid = captureSnapshot().hwid;
  } catch {
    return null;
  }

  try {
    const res = await fetch(`${licenseServerUrl()}/api/check`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ licenseId: current.license.licenseId, hwid }),
      signal: AbortSignal.timeout(5_000),
    });
    if (!res.ok) return null;
    const body = (await res.json()) as { ok?: boolean; revoked?: boolean };
    if (body.ok && body.revoked === true) {
      markLocallyRevoked(dataDir, current.license.licenseId);
      return guardLicense({ dataDir, appVersion });
    }
  } catch {
    // Offline forensic labs remain usable when the server is unreachable.
  }
  return null;
}
