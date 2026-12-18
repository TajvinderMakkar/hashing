// Signed revocation list verification. Fails closed if the bundled list is tampered with.
import { verify } from 'node:crypto';
import { existsSync, readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { canonicalJson, REVOCATION_SIGN_PREFIX } from './canonical';
import { VENDOR_PUBLIC_KEY } from './pubkey';

interface RevocationDoc {
  epoch: number;
  ids: string[];
  updatedAt?: string;
  sig: string;
}

let cached: { ok: boolean; epoch: number; ids: Set<string>; error?: string } | null = null;

function resolveRevocationFile(explicitPath?: string): string {
  if (explicitPath) return explicitPath;
  if (process.env.HV_REVOCATIONS_PATH) return process.env.HV_REVOCATIONS_PATH;
  const nextToMain = join(__dirname, 'revocations.json');
  if (existsSync(nextToMain)) return nextToMain;
  const resPath = (process as NodeJS.Process & { resourcesPath?: string }).resourcesPath;
  if (resPath) {
    const res = join(resPath, 'revocations.json');
    if (existsSync(res)) return res;
  }
  return resolve(__dirname, '..', '..', '..', 'data', 'revocations.json');
}

export function resetRevocationCache(): void {
  cached = null;
}

export function loadRevocations(explicitPath?: string): { ok: boolean; epoch: number; ids: Set<string>; error?: string } {
  if (cached && !explicitPath) return cached;
  const file = resolveRevocationFile(explicitPath);
  if (!existsSync(file)) {
    const r = { ok: false, epoch: 0, ids: new Set<string>(), error: 'Revocation list is missing.' };
    if (!explicitPath) cached = r;
    return r;
  }
  try {
    const raw = JSON.parse(readFileSync(file, 'utf8')) as RevocationDoc;
    if (typeof raw.epoch !== 'number' || !Array.isArray(raw.ids) || typeof raw.sig !== 'string') {
      const r = { ok: false, epoch: 0, ids: new Set<string>(), error: 'Revocation list format is invalid.' };
      if (!explicitPath) cached = r;
      return r;
    }
    const body = REVOCATION_SIGN_PREFIX + canonicalJson({
      epoch: raw.epoch,
      ids: raw.ids,
      ...(raw.updatedAt !== undefined ? { updatedAt: raw.updatedAt } : {}),
    });
    const valid = verify(null, Buffer.from(body, 'utf8'), VENDOR_PUBLIC_KEY, Buffer.from(raw.sig, 'base64'));
    if (!valid) {
      const r = { ok: false, epoch: 0, ids: new Set<string>(), error: 'Revocation list signature verification failed.' };
      if (!explicitPath) cached = r;
      return r;
    }
    const r = { ok: true, epoch: raw.epoch, ids: new Set(raw.ids.map(String)) };
    if (!explicitPath) cached = r;
    return r;
  } catch {
    const r = { ok: false, epoch: 0, ids: new Set<string>(), error: 'Revocation list could not be read.' };
    if (!explicitPath) cached = r;
    return r;
  }
}

export function checkRevocation(
  licenseId: string,
  _licenseEpoch = 0,
  explicitPath?: string,
): { ok: boolean; code?: 'REVOKED' | 'REVOCATION_CORRUPT' } {
  const rev = loadRevocations(explicitPath);
  if (!rev.ok) return { ok: false, code: 'REVOCATION_CORRUPT' };
  if (rev.ids.has(licenseId)) return { ok: false, code: 'REVOKED' };
  return { ok: true };
}
