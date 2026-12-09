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
export type JobKind = 'file_hash' | 'image_scan' | 'verify_expected' | 'verify_manifest' | 'compare' | 'library_import';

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
  kind: 'file' | 'archive' | 'manifest_entry' | 'compare_pair' | 'image';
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

// ---- images (engine/core/src/image_analysis.cpp) ----
export type PerceptualAlgo = 'phash' | 'dhash' | 'ahash' | 'whash' | 'pdq';
export type SimilarityAlgo = 'pixel' | PerceptualAlgo;

export interface ImagePerceptual {
  ahash: string;
  dhash: string;
  phash: string;
  whash: string;
  pdq: string;
  pdqQuality: number;
}

export interface ImageDetail {
  format: string;
  width: number;
  height: number;
  frames: number;
  bitDepth: number;
  channels: number;
  orientation: number;
  notes: string[];
  pixelSha256?: string;
  metadataSha256?: string | null;
  metadata?: { kind: string; size: number }[];
  exif?: { make: string; model: string; software: string; dateTimeOriginal: string; dateTime: string } | null;
  perceptual?: ImagePerceptual;
  thumbnail?: string | null;
  error?: string;
  errorCode?: string;
}

export interface ImageCompare {
  a: ImageDetail;
  b: ImageDetail;
  sameDimensions: boolean;
  pixelEqual: boolean | null;
  metadataEqual: boolean | null;
  distances?: Record<PerceptualAlgo, number>;
  thresholds?: Record<PerceptualAlgo, number>;
  bits?: Record<PerceptualAlgo, number>;
  error?: string;
}

export interface SimilarMember {
  itemId: number;
  jobId: number;
  path: string;
  format: string;
  width: number;
  height: number;
  thumbnail: string | null;
  distance: number;
}

export interface SimilarGroup {
  index: number;
  size: number;
  maxDistance: number;
  truncated: boolean;
  members: SimilarMember[];
}

export interface SimilarityGroups {
  algorithm: SimilarityAlgo;
  maxDistance: number;
  images: number;
  considered: number;
  totalGroups: number;
  totalFiles: number;
  groups: SimilarGroup[];
}

export interface SimilarityQuery {
  algorithm: SimilarityAlgo;
  maxDistance: number;
  query: { path?: string; image?: ImageDetail; hash?: string } & Partial<SimilarMember>;
  searched: number;
  found: number;
  usedIndex: boolean;
  truncated: boolean;
  hits: SimilarMember[];
}

export interface ManifestInfo {
  format: string;
  entries: number;
  algorithms: string[];
  warnings: string[];
  preview: string[];
  baseDir: string;
}
