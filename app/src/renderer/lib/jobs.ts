import type { Job } from '../api/types';
import type { T } from '../i18n';
import { baseName } from './format';

export function jobTitle(j: Job, t: T): string {
  const p = j.params ?? {};
  switch (j.kind) {
    case 'file_hash':
    case 'image_scan':
    case 'video_scan': {
      const inputs: string[] = p.inputs ?? [];
      if (inputs.length === 0) return j.displayId;
      return inputs.length === 1 ? baseName(inputs[0]!) : t('job.titleMany', '{first} and {n} more', { first: baseName(inputs[0]!), n: inputs.length - 1 });
    }
    case 'verify_expected':
      return baseName(p.path ?? j.displayId);
    case 'verify_manifest':
      return baseName(p.manifest ?? j.displayId);
    case 'compare':
      return `${baseName(p.a ?? '')} ↔ ${baseName(p.b ?? '')}`;
    case 'library_import':
      return p.name ?? baseName(p.path ?? '');
    default:
      return j.displayId;
  }
}

export function jobKindLabel(kind: string, t: T): string {
  return (
    {
      file_hash: t('kind.file_hash', 'Hash files'),
      image_scan: t('kind.image_scan', 'Image scan'),
      video_scan: t('kind.video_scan', 'Video scan'),
      verify_expected: t('kind.verify_expected', 'Verify expected hash'),
      verify_manifest: t('kind.verify_manifest', 'Verify checksum file'),
      compare: t('kind.compare', 'Compare'),
      library_import: t('kind.library_import', 'Import hash library'),
    }[kind] ?? kind
  );
}

// One status for the whole job, for tables and badges.
export function jobVerdict(j: Job): string {
  if (j.state === 'running' || j.state === 'queued' || j.state === 'paused' || j.state === 'interrupted') return j.state;
  if (j.state === 'failed') return 'failed';
  if (j.state === 'cancelled') return 'cancelled';
  const c: Record<string, number> = j.summary?.counts ?? {};
  if ((c.mismatch ?? 0) > 0) return 'mismatch';
  if ((c.error ?? 0) > 0) return 'error';
  if ((c.missing ?? 0) > 0 || (c.changed ?? 0) > 0) return (c.changed ?? 0) > 0 ? 'changed' : 'missing';
  if ((c.match ?? 0) > 0) return j.kind === 'file_hash' ? 'verified' : 'match';
  return 'completed';
}

export function jobAlgorithms(j: Job): string[] {
  const p = j.params ?? {};
  if (Array.isArray(p.algorithms)) return p.algorithms;
  if (typeof p.algorithm === 'string') return [p.algorithm];
  if (j.kind === 'compare' || j.kind === 'image_scan' || j.kind === 'video_scan') return ['sha256'];
  return [];
}
