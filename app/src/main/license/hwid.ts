// Native hardware-ID bridge backed by app/native/hv_hwid.node.
import { existsSync } from 'node:fs';
import { createRequire } from 'node:module';
import { join, resolve } from 'node:path';

export interface HardwareSnapshot {
  ssdH: string;
  macH: string[];
  hwid: string;
  ssdPresent: boolean;
  macCount: number;
}

export interface HardwareCheckResult {
  ok: boolean;
  code: 'OK' | 'SSD_CHANGED' | 'MAC_CHANGED' | 'CORRUPT' | 'NATIVE_MISSING';
}

export interface SealedBlob {
  iv: string;
  tag: string;
  ct: string;
}

export interface NativeHwidAddon {
  snapshot(): HardwareSnapshot;
  strictCheck(licSsdH: string, licMacH: string[], licHwid?: string): HardwareCheckResult;
  hasFeature(features: string[], feature: string): boolean;
  diagnostics(): { ssdPresent: boolean; macCount: number; native: boolean };
  openPortable(iv: string, tag: string, ct: string): string | null;
  sealLocal(plaintext: string): SealedBlob | null;
  openLocal(iv: string, tag: string, ct: string): string | null;
}

let cachedAddon: NativeHwidAddon | null = null;

function resolveAddonPath(): string {
  if (process.env.HV_HWID_ADDON && existsSync(process.env.HV_HWID_ADDON)) {
    return process.env.HV_HWID_ADDON;
  }
  const candidates: string[] = [];
  const resPath = (process as NodeJS.Process & { resourcesPath?: string }).resourcesPath;
  if (resPath) {
    candidates.push(join(resPath, 'native', 'hv_hwid.node'));
  }
  // out/main/main.cjs -> ../../native/hv_hwid.node
  candidates.push(resolve(__dirname, '..', '..', 'native', 'hv_hwid.node'));
  // src/main/license -> ../../../native/hv_hwid.node
  candidates.push(resolve(__dirname, '..', '..', '..', 'native', 'hv_hwid.node'));
  for (const p of candidates) {
    if (existsSync(p)) return p;
  }
  throw new Error(`Native hardware module missing (checked: ${candidates.join(', ')})`);
}

export function getAddon(): NativeHwidAddon {
  if (cachedAddon) return cachedAddon;
  const req = createRequire(join(__dirname, 'hwid.cjs'));
  cachedAddon = req(resolveAddonPath()) as NativeHwidAddon;
  return cachedAddon;
}

export function captureSnapshot(): HardwareSnapshot {
  return getAddon().snapshot();
}

export function strictHardwareCheck(licSsdH: string, licMacH: string[], licHwid: string): HardwareCheckResult {
  return getAddon().strictCheck(licSsdH, licMacH, licHwid);
}

export function hasNativeFeature(features: string[], feature: string): boolean {
  return getAddon().hasFeature(features, feature);
}

export function openPortableEnvelope(iv: string, tag: string, ct: string): string | null {
  return getAddon().openPortable(iv, tag, ct);
}

export function sealLocalStorage(plaintext: string): SealedBlob | null {
  return getAddon().sealLocal(plaintext);
}

export function openLocalStorage(iv: string, tag: string, ct: string): string | null {
  return getAddon().openLocal(iv, tag, ct);
}

export function displayMachineId(hwidHex: string): string {
  if (!hwidHex || hwidHex.length < 30) return 'HV-UNAVAILABLE';
  const clean = Buffer.from(hwidHex, 'hex')
    .subarray(0, 15)
    .toString('base64')
    .replace(/[^A-Za-z0-9]/g, '')
    .toUpperCase();
  const groups = (clean.match(/.{1,5}/g) ?? []).slice(0, 3);
  return 'HV-' + (groups.length === 3 ? groups.join('-') : hwidHex.slice(0, 15).toUpperCase());
}
