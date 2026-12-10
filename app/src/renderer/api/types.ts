// Shapes returned by the engine (see engine/core/src/service.cpp and json_views.cpp).

export interface Algorithm {
  key: string;
  name: string;
  bits: number;
  family: 'cryptographic' | 'checksum' | 'keyed' | 'fuzzy';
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

export interface GpuDevice {
  index: number;
  name: string;
  computeCapability: string;
  memoryBytes: number;
  multiprocessors: number;
  clockMHz: number;
  integrated: boolean;
  display: boolean;
  usable: boolean;
  reason: string;
  active: boolean;
}

export interface ComputeStatus {
  included: boolean;
  loaded: boolean;
  mode: 'auto' | 'cpu';
  active: boolean;
  device: string;
  reason: string;
  driverVersion: string;
  runtimeVersion: string;
  build: string;
  devices: GpuDevice[];
  thresholds: { pairsMinComparisons: number; pairsGpuSpeedup: number; tilesMinBatch: number };
  counters: { gpuOperations: number; cpuFallbacks: number; lastFallback: string };
  videoDecoders: string[];
  nvdecBuiltIn: boolean;
}

export interface SelftestReport {
  status: ComputeStatus;
  checks: { name: string; passed: boolean; detail: string }[];
  timings: { operation: 'perceptual' | 'pairs'; size: number; cpuMs: number; gpuMs: number | null }[];
  passed: boolean;
  gpuTested: boolean;
  summary: string;
  reportFile: string;
  createdUtc: string;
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
export type JobKind = 'file_hash' | 'image_scan' | 'video_scan' | 'verify_expected' | 'verify_manifest' | 'compare' | 'library_import';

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
  kind: 'file' | 'archive' | 'manifest_entry' | 'compare_pair' | 'image' | 'video';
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
  media?: { durationMs: number; width?: number; height?: number; codec?: string; fps?: number };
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

// ---- videos (engine/core/src/video_analysis.cpp) ----
export type SampleMode = 'scene' | 'keyframes' | 'interval' | 'all';

export interface VideoStream {
  index: number;
  type: 'video' | 'audio' | 'subtitle' | 'data' | 'attachment';
  codec: string;
  codecLong: string;
  profile?: string;
  width?: number;
  height?: number;
  pixFmt?: string;
  bitDepth?: number;
  fps?: number;
  coverArt?: boolean;
  sampleRate?: number;
  channels?: number;
  language?: string;
  frames?: number;
  bitrate?: number;
  durationMs?: number;
  packets?: number;
  bytes?: number;
  sha256?: string;
}

export interface VideoFrame {
  index: number;
  ptsMs: number;
  key: boolean;
  scene: boolean;
  sha256: string;
  phash: string;
  dhash: string;
}

export interface VideoDetail {
  container: string;
  containerLong: string;
  durationMs: number;
  bitrate: number;
  tags: Record<string, string>;
  videoStream: number;
  streams: VideoStream[];
  notes: string[];
  decoder?: string;
  frameFormat?: string;
  framesDecoded?: number;
  keyframes?: number;
  decodeErrors?: number;
  mode?: SampleMode;
  intervalMs?: number;
  sceneThreshold?: number;
  scenes?: number;
  framesSampled?: number;
  framesTruncated?: boolean;
  firstFrames?: VideoFrame[];
  fingerprintSeconds?: number;
  usableSeconds?: number;
  thumb?: string;
  error?: string;
  errorCode?: string;
}

export type TimelineState = 'same' | 'different' | 'missing' | 'flat';
export interface Timeline {
  maxDistance: number;
  aligned: boolean;
  offsetSec?: number;
  matchedSeconds?: number;
  comparedSeconds?: number;
  meanDistance?: number;
  same: number;
  different: number;
  missing: number;
  flat: number;
  usableA: number;
  usableB: number;
  verdict: 'same_content' | 'overlapping' | 'different';
  cells: [number, number, number, TimelineState][]; // [aSecond, bSecond, distance, state]
}

export interface VideoCompare {
  a: VideoDetail;
  b: VideoDetail;
  streams: { type: string; a: number; b: number | null; equal: boolean }[];
  frames?: { mode: SampleMode; sameMode: boolean; sampledA: number; sampledB: number; identical: number; allIdentical: boolean };
  timeline?: Timeline;
  error?: string;
}

export interface VideoMember {
  itemId: number;
  jobId: number;
  path: string;
  container: string;
  codec: string;
  width: number;
  height: number;
  durationMs: number;
  fps: number;
  seconds: number;
  usableSeconds: number;
  mode: string;
  framesSampled: number;
  thumbnail: string | null;
  alignment?: { offsetSec: number; matchedSeconds: number; comparedSeconds: number; meanDistance: number } | null;
}

export interface VideoGroups {
  maxDistance: number;
  videos: number;
  considered: number;
  totalGroups: number;
  totalFiles: number;
  groups: { index: number; size: number; truncated: boolean; members: VideoMember[] }[];
}

export interface VideoLocateHit extends VideoMember {
  atMs: number;
  distance?: number;
  match?: { source: 'frame' | 'fingerprint'; second?: number; frameIndex?: number; frameSha256?: string };
}

export interface VideoLocate {
  query: { kind: 'image' | 'video'; path?: string; phash?: string; seconds?: number; usableSeconds?: number };
  maxDistance: number;
  searched: number;
  found: number;
  truncated: boolean;
  hits: VideoLocateHit[];
}

export interface VideoFrames {
  video: VideoMember;
  intervalMs: number;
  total: number;
  offset: number;
  frames: VideoFrame[];
}

export interface TimelineCompare extends Timeline {
  a: VideoMember | { path: string; video: VideoDetail };
  b: VideoMember | { path: string; video: VideoDetail };
}

// ---- TLSH similarity (engine/core/src/fuzzy.cpp), in a two-file compare's detail.fuzzy ----
export type TlshVerdict = 'very_similar' | 'similar' | 'weakly_similar' | 'not_similar';
export interface FuzzyCompare {
  algorithm: 'tlsh';
  a: string | null; // "T1" + hex; null when the file is too small or uniform for TLSH
  b: string | null;
  distance?: number; // 0 = near identical; absent when either digest is missing
  distanceIgnoringLength?: number;
  verdict?: TlshVerdict;
  falsePositivePercent?: number; // the CTC 2013 paper's rate for this tier; absent for not_similar
  note?: string;
}

export interface ManifestInfo {
  format: string;
  entries: number;
  algorithms: string[];
  warnings: string[];
  preview: string[];
  baseDir: string;
}
