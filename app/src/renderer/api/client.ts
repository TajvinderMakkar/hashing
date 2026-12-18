// Typed access to the engine and to native operations, via the preload bridge.
import type { EngineEvent, EngineMethod, EngineStatus, HashVaultBridge, LicenseStatusInfo, NativeOp } from '@shared/ipc';

declare global {
  interface Window {
    hashvault: HashVaultBridge;
  }
}

export class ApiError extends Error {
  constructor(message: string, public kind: string, public code?: number) {
    super(message);
  }
}

export async function call<T>(method: EngineMethod, params: object = {}): Promise<T> {
  const r = await window.hashvault.engine<T>(method, params);
  if (!r.ok) throw new ApiError(r.error.message, r.error.kind, r.error.code);
  return r.value;
}

export async function native<T>(op: NativeOp, params: object = {}): Promise<T> {
  const r = await window.hashvault.native<T>(op, params);
  if (!r.ok) throw new ApiError(r.error.message, r.error.kind, r.error.code);
  return r.value;
}

export const onEngineEvent = (cb: (e: EngineEvent) => void) => window.hashvault.onEngineEvent(cb);
export const onEngineStatus = (cb: (s: EngineStatus) => void) => window.hashvault.onEngineStatus(cb);
export const onLicenseStatus = (cb: (s: LicenseStatusInfo) => void) => window.hashvault.onLicenseStatus(cb);
export const pathForFile = (f: File) => window.hashvault.pathForFile(f);

export function errorMessage(e: unknown): string {
  if (e instanceof Error) return e.message;
  return String(e);
}
