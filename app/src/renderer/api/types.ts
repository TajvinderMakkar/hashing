// Shapes returned by the engine (see engine/core/src/service.cpp and json_views.cpp).

export interface Algorithm {
  key: string;
  name: string;
  bits: number;
  family: 'cryptographic' | 'checksum' | 'keyed';
  fipsApproved: boolean;
  legacy: boolean;
  keyed: boolean;
}

export interface EngineInfo {
  name: string;
  version: string;
  protocolVersion: number;
  pid: number;
  cpu: { brand: string; threads: number; simd: string; shaNi: boolean };
  device: string;
  gpu: { available: boolean; included: boolean; reason: string; name?: string };
  libraries: { name: string; version: string }[];
  dataDir: string;
  logFile: string;
  network: string;
  windowsUser: string;
}

export interface LiveJob {
  jobId: number;
  displayId: string;
  kind: string;
  state: JobState;
  phase: string;
  filesTotal: number;
  filesDone: number;
  filesFailed: number;
  bytesTotal: number;
  bytesDone: number;
  mismatches: number;
  bytesPerSec: number;
  etaSeconds: number | null;
  currentFile: string;
  device: string;
  counts: Record<string, number>;
}

export interface EngineHealth {
  state: 'ready' | 'busy';
  cpuPercent: number;
  queue: number;
  activeJobs: LiveJob[];
  uptimeSeconds: number;
}

export type JobState = 'queued' | 'running' | 'paused' | 'completed' | 'cancelled' | 'failed' | 'interrupted';
export type JobKind = 'file_hash' | 'verify_expected' | 'verify_manifest' | 'compare' | 'library_import';

export interface Job {
  id: number;
  displayId: string;
  kind: JobKind;
  state: JobState;
  caseId: number | null;
  params: Record<string, any>;
  createdUtc: number;
  startedUtc: number | null;
  finishedUtc: number | null;
  filesTotal: number;
  bytesTotal: number;
  filesDone: number;
  bytesDone: number;
  filesFailed: number;
  mismatches: number;
  device: string;
  summary: Record<string, any>;
  error: string;
  live?: LiveJob | null;
}

export type ItemStatus = 'ok' | 'match' | 'mismatch' | 'changed' | 'missing' | 'new' | 'moved' | 'error' | 'cancelled';

export interface Item {
  id: number;
  jobId: number;
  seq: number;
  kind: 'file' | 'archive' | 'manifest_entry' | 'compare_pair';
  path: string;
  rel: string;
  size: number | null;
  mtimeUtc: number | null;
  status: ItemStatus;
  error: string;
  cached: boolean;
  seconds: number;
  finishedUtc: number;
  digests: Record<string, string>;
  detail: any;
  acknowledgedBy: string;
  acknowledgedUtc: number | null;
}

export interface Probe {
  path: string;
  exists: boolean;
  isDir?: boolean;
  type?: string;
  label?: string;
  category?: 'image' | 'video' | 'audio' | 'archive' | 'disk' | 'document' | 'folder' | 'other';
  size?: number;
  entries?: number;
  entriesCapped?: boolean;
  mtimeUtc?: number;
  error?: string;
}

export interface Stats {
  jobsToday: { total: number; completed: number; active: number; other: number };
  filesToday: { count: number; bytes: number };
  unacknowledgedMismatches: number;
  pendingReview: number;
  cacheEntries: number;
  digestRecords: number;
  queue: number;
}

export interface Case {
  id: number;
  code: string;
  title: string;
  createdUtc: number;
  archived: boolean;
  jobCount: number;
}

export interface AuditEntry {
  id: number;
  tsUtc: number;
  actor: string;
  action: string;
  details: Record<string, unknown>;
  hash: string;
}

export interface Library {
  id: number;
  name: string;
  classification: 'known_good' | 'known_bad' | 'unknown';
  source: string;
  format: string;
  algorithms: string[];
  entries: number;
  importedUtc: number;
  jobId: number | null;
}

export interface LibraryHit {
  libraryId: number;
  libraryName: string;
  classification: Library['classification'];
  algorithm: string;
  fileName: string;
}

export interface ManifestInfo {
  format: string;
  entries: number;
  algorithms: string[];
  warnings: string[];
  preview: string[];
  baseDir: string;
}
