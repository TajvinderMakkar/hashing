// IPC contract shared by main, preload and renderer. Every renderer -> main message is
// validated against these zod schemas in the main process before anything happens.
import { z } from 'zod';

const id = z.number().int().nonnegative().max(Number.MAX_SAFE_INTEGER);
const text = (max = 4096) => z.string().max(max);
const pathStr = z.string().min(1).max(32767).refine((s) => !s.includes('\0'), 'Invalid path');
const algoKey = z.string().regex(/^[a-z0-9-]{2,20}$/);
const hmacKey = z.object({ encoding: z.enum(['utf8', 'hex']), value: text(1024) }).strict();
const walk = z
  .object({
    recursive: z.boolean().optional(),
    include: z.array(text(260)).max(100).optional(),
    exclude: z.array(text(260)).max(100).optional(),
    includeHidden: z.boolean().optional(),
    includeSystem: z.boolean().optional(),
  })
  .strict();
const imageOptions = z
  .object({ pixel: z.boolean().optional(), metadata: z.boolean().optional(), perceptual: z.boolean().optional(), thumbnail: z.boolean().optional() })
  .strict();
export const perceptualAlgos = ['phash', 'dhash', 'ahash', 'whash', 'pdq'] as const;
const similarityAlgo = z.enum(['pixel', ...perceptualAlgos]);
const imageScope = z.object({ jobId: id.optional(), caseId: id.optional() }).strict();
export const sampleModes = ['scene', 'keyframes', 'interval', 'all'] as const;
const videoOptions = z
  .object({
    streams: z.boolean().optional(),
    frames: z.boolean().optional(),
    mode: z.enum(sampleModes).optional(),
    intervalSec: z.number().min(0.04).max(3600).optional(),
    sceneThreshold: z.number().int().min(1).max(255).optional(),
    fingerprint: z.boolean().optional(),
    thumbnail: z.boolean().optional(),
    hwDecode: z.boolean().optional(),
  })
  .strict();
const videoDistance = z.number().int().min(0).max(32);
const videoSide = z.union([z.object({ itemId: id }).strict(), z.object({ path: pathStr }).strict()]);

export const jobParams = {
  file_hash: z
    .object({
      inputs: z.array(pathStr).min(1).max(100000),
      algorithms: z.array(algoKey).max(20),
      piecewiseBlockSize: z.number().int().min(0).max(2 ** 32).optional(),
      useCache: z.boolean().optional(),
      archiveEntries: z.boolean().optional(),
      compareWithHistory: z.boolean().optional(),
      walk: walk.optional(),
      image: imageOptions.optional(),
      video: videoOptions.optional(),
    })
    .strict(),
  video_scan: z
    .object({
      inputs: z.array(pathStr).min(1).max(100000),
      algorithms: z.array(algoKey).max(20).optional(),
      detectByContent: z.boolean().optional(),
      video: videoOptions.optional(),
      walk: walk.optional(),
    })
    .strict(),
  image_scan: z
    .object({
      inputs: z.array(pathStr).min(1).max(100000),
      algorithms: z.array(algoKey).max(20).optional(),
      thumbnails: z.boolean().optional(),
      detectByContent: z.boolean().optional(),
      walk: walk.optional(),
    })
    .strict(),
  verify_expected: z.object({ path: pathStr, expected: text(1024), algorithm: algoKey.optional() }).strict(),
  verify_manifest: z
    .object({ manifest: pathStr, baseDir: pathStr.optional(), algorithm: algoKey.optional(), detectNew: z.boolean().optional() })
    .strict(),
  compare: z
    .object({ a: pathStr, b: pathStr, algorithms: z.array(algoKey).max(20).optional(), byteDiff: z.boolean().optional(), imageCompare: z.boolean().optional(), videoCompare: z.boolean().optional(), walk: walk.optional() })
    .strict(),
  library_import: z
    .object({ path: pathStr, name: text(200), classification: z.enum(['known_good', 'known_bad', 'unknown']), format: z.enum(['auto', 'nsrl', 'list']).optional() })
    .strict(),
} as const;
export type JobKind = keyof typeof jobParams;

const jobStart = z.discriminatedUnion('kind', [
  z.object({ kind: z.literal('file_hash'), params: jobParams.file_hash, caseId: id.nullable().optional(), hmacKey: hmacKey.optional() }).strict(),
  z.object({ kind: z.literal('image_scan'), params: jobParams.image_scan, caseId: id.nullable().optional(), hmacKey: hmacKey.optional() }).strict(),
  z.object({ kind: z.literal('video_scan'), params: jobParams.video_scan, caseId: id.nullable().optional(), hmacKey: hmacKey.optional() }).strict(),
  z.object({ kind: z.literal('verify_expected'), params: jobParams.verify_expected, caseId: id.nullable().optional(), hmacKey: hmacKey.optional() }).strict(),
  z.object({ kind: z.literal('verify_manifest'), params: jobParams.verify_manifest, caseId: id.nullable().optional() }).strict(),
  z.object({ kind: z.literal('compare'), params: jobParams.compare, caseId: id.nullable().optional(), hmacKey: hmacKey.optional() }).strict(),
  z.object({ kind: z.literal('library_import'), params: jobParams.library_import }).strict(),
]);

const empty = z.object({}).strict();
const page = { offset: z.number().int().min(0).optional(), limit: z.number().int().min(1).max(5000).optional() };

// Engine methods the renderer may call, with their parameter schemas.
export const engineMethods = {
  'engine.info': empty,
  'engine.health': empty,
  'algorithms.list': empty,
  'hash.text': z.object({ text: text(16 * 1024 * 1024), algorithms: z.array(algoKey).min(1).max(20), hmacKey: hmacKey.optional() }).strict(),
  'fs.probe': z.object({ paths: z.array(pathStr).min(1).max(10000) }).strict(),
  'manifest.inspect': z.object({ path: pathStr, algorithm: algoKey.optional() }).strict(),
  'job.start': jobStart,
  'job.pause': z.object({ jobId: id }).strict(),
  'job.resume': z.object({ jobId: id }).strict(),
  'job.cancel': z.object({ jobId: id }).strict(),
  'job.resumeInterrupted': z.object({ jobId: id, hmacKey: hmacKey.optional() }).strict(),
  'job.list': z.object({ ...page, state: text(20).optional(), caseId: id.optional() }).strict(),
  'job.get': z.union([z.object({ jobId: id }).strict(), z.object({ displayId: text(40) }).strict()]),
  'job.results': z.object({ jobId: id, ...page, status: text(20).optional() }).strict(),
  'job.item': z.object({ itemId: id }).strict(),
  'job.delete': z.object({ jobId: id }).strict(),
  'results.acknowledge': z.object({ itemId: id }).strict(),
  'results.findByDigest': z.object({ value: text(256), limit: z.number().int().min(1).max(500).optional() }).strict(),
  'db.stats': z.object({ sinceUtc: z.number().int().min(0) }).strict(),
  'settings.get': empty,
  'settings.set': z.object({ key: z.string().regex(/^[A-Za-z0-9_.-]{1,100}$/), value: z.json() }).strict(),
  'cache.clear': empty,
  'cases.list': z.object({ includeArchived: z.boolean().optional() }).strict(),
  'cases.create': z.object({ code: z.string().min(1).max(64), title: z.string().min(1).max(200) }).strict(),
  'cases.update': z.object({ caseId: id, title: z.string().min(1).max(200), archived: z.boolean() }).strict(),
  'audit.list': z.object({ ...page }).strict(),
  'audit.verify': empty,
  'libraries.list': empty,
  'libraries.delete': z.object({ libraryId: id }).strict(),
  'libraries.lookup': z.object({ value: text(256) }).strict(),
  'similarity.groups': z
    .object({
      scope: imageScope.optional(),
      algorithm: similarityAlgo.optional(),
      maxDistance: z.number().int().min(0).max(256).optional(),
      minPdqQuality: z.number().int().min(0).max(100).optional(),
      ...page,
    })
    .strict(),
  'similarity.query': z
    .object({
      itemId: id.optional(),
      path: pathStr.optional(),
      hash: z.string().regex(/^[0-9a-fA-F]{16}$|^[0-9a-fA-F]{64}$/).optional(),
      algorithm: similarityAlgo.optional(),
      maxDistance: z.number().int().min(0).max(256).optional(),
      minPdqQuality: z.number().int().min(0).max(100).optional(),
      scope: imageScope.optional(),
      limit: z.number().int().min(1).max(5000).optional(),
    })
    .strict()
    .refine((o) => [o.itemId, o.path, o.hash].filter((v) => v !== undefined).length === 1, 'Give exactly one of itemId, path or hash.'),
  'video.frames': z.object({ itemId: id, ...page }).strict(),
  'video.groups': z.object({ scope: imageScope.optional(), maxDistance: videoDistance.optional(), ...page }).strict(),
  'video.locate': z
    .object({
      path: pathStr.optional(),
      hash: z.string().regex(/^[0-9a-fA-F]{16}$/).optional(),
      scope: imageScope.optional(),
      maxDistance: videoDistance.optional(),
      limit: z.number().int().min(1).max(500).optional(),
    })
    .strict()
    .refine((o) => (o.path === undefined) !== (o.hash === undefined), 'Give exactly one of path or hash.'),
  'video.compareTimeline': z.object({ a: videoSide, b: videoSide, maxDistance: videoDistance.optional() }).strict(),
  'compute.status': empty,
  'compute.setMode': z.object({ mode: z.enum(['auto', 'cpu']) }).strict(),
  'compute.selectDevice': z.object({ index: z.number().int().min(0).max(7) }).strict(),
  'compute.selftest': empty,
} as const;
export type EngineMethod = keyof typeof engineMethods;

// File Tools screen (main/filetools).
export const toolAlgos = ['md5', 'sha1', 'sha256', 'sha384', 'sha512', 'sha3', 'blake3', 'crc32', 'xxh32'] as const;
export const toolActions = [
  'hash', 'hmac', 'verify', 'merkle', 'duplicates', 'compare', 'details', 'json', 'report', 'chain', 'chain-verify',
  'signature', 'entropy', 'archive-list', 'archive-hash', 'archive-verify', 'doc-text', 'doc-meta', 'doc-pages',
  'image-meta', 'video-meta', 'video-frames',
] as const;
const toolOptions = z
  .object({
    algorithms: z.array(z.enum(toolAlgos)).min(1).max(9),
    rounds: z.number().int().min(1).max(1000000),
    engine: z.enum(['cpu', 'gpu']),
    hmacAlgorithm: z.enum(toolAlgos),
    key: text(1024),
    text: text(16 * 1024 * 1024),
    full: z.boolean(),
    metadata: z.boolean(),
    masterHash: z.boolean(),
  })
  .partial()
  .strict();

// Native (main-process) operations.
export const nativeOps = {
  'tools.add': z.object({ paths: z.array(pathStr).min(1).max(100000) }).strict(),
  'tools.list': z.object({}).strict(),
  'tools.clear': z.object({}).strict(),
  'tools.run': z.object({ action: z.enum(toolActions), indexes: z.array(id).min(1).max(200000), options: toolOptions }).strict(),
  'tools.status': z.object({}).strict(),
  'tools.cancel': z.object({}).strict(),
  'tools.text': z.object({ text: text(16 * 1024 * 1024), algorithm: z.enum(toolAlgos), rounds: z.number().int().min(1).max(1000000), key: text(1024).optional() }).strict(),
  'tools.save': z.object({ kind: z.enum(['csv', 'json', 'pdf', 'html', 'tree', 'chain', 'text']) }).strict(),
  'tools.trace': z.object({}).strict(),
  'tools.info': z.object({}).strict(),
  'dialog.open': z.object({ kind: z.enum(['files', 'folder', 'manifest', 'library']), multi: z.boolean().optional(), title: text(200).optional() }).strict(),
  'export.save': z.object({ jobId: id, format: z.enum(['csv', 'json', 'checksum', 'dfxml']), algorithm: algoKey.optional(), suggestedName: text(200) }).strict(),
  'report.pdf': z.object({ jobId: id, suggestedName: text(200) }).strict(),
  'clipboard.write': z.object({ text: text(16 * 1024 * 1024) }).strict(),
  'shell.showItem': z.object({ path: pathStr }).strict(),
  'shell.openLogs': empty,
  'shell.openLicense': z.object({ doc: z.enum(['eula', 'thirdParty', 'sourceOffer']) }).strict(),
  'app.info': empty,
  'engine.restart': empty,
  'license.status': empty,
  'license.request': empty,
  'license.exportRequest': empty,
  'license.activateKey': z.object({ key: z.string().trim().min(4).max(128) }).strict(),
  'license.importFile': empty,
  'license.importText': z.object({ text: text(64 * 1024) }).strict(),
  'license.clear': empty,
} as const;
export type NativeOp = keyof typeof nativeOps;

export type LicenseCode =
  | 'OK'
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

export interface LicenseDetailsInfo {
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

export interface LicenseStatusInfo {
  ok: boolean;
  code: LicenseCode;
  message: string;
  machineId: string;
  ssdPresent: boolean;
  macCount: number;
  license?: LicenseDetailsInfo;
}

export interface ActivationRequestInfo {
  displayId: string;
  ssdPresent: boolean;
  macCount: number;
  requestBlob: string;
}

export type EngineState = 'starting' | 'ready' | 'busy' | 'restarting' | 'failed';
export interface EngineStatus {
  state: EngineState;
  message?: string;
  version?: string;
  restarts: number;
}

export interface EngineEvent {
  method: string;
  params: unknown;
}

export type IpcResult<T> = { ok: true; value: T } | { ok: false; error: { message: string; kind: string; code?: number } };

// The API exposed on window.hashvault by the preload script.
export interface HashVaultBridge {
  engine<T = unknown>(method: EngineMethod, params?: unknown): Promise<IpcResult<T>>;
  native<T = unknown>(op: NativeOp, params?: unknown): Promise<IpcResult<T>>;
  pathForFile(file: File): string;
  onEngineEvent(cb: (e: EngineEvent) => void): () => void;
  onEngineStatus(cb: (s: EngineStatus) => void): () => void;
  onLicenseStatus(cb: (s: LicenseStatusInfo) => void): () => void;
}

export const CHANNEL_ENGINE = 'hv:engine';
export const CHANNEL_NATIVE = 'hv:native';
export const CHANNEL_EVENT = 'hv:event';
export const CHANNEL_STATUS = 'hv:status';
export const CHANNEL_LICENSE = 'hv:license';
