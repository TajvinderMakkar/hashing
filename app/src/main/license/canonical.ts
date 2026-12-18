// Deterministic canonical JSON serialization for Ed25519 signing and verification.
export function canonicalJson(value: unknown): string {
  if (value === null || typeof value !== 'object') return JSON.stringify(value);
  if (Array.isArray(value)) return '[' + value.map(canonicalJson).join(',') + ']';
  const obj = value as Record<string, unknown>;
  const keys = Object.keys(obj).filter((k) => obj[k] !== undefined).sort();
  return '{' + keys.map((k) => JSON.stringify(k) + ':' + canonicalJson(obj[k])).join(',') + '}';
}

export const LICENSE_SIGN_PREFIX = 'HV-LIC-V1\n';
export const REVOCATION_SIGN_PREFIX = 'HV-REV-V1\n';
