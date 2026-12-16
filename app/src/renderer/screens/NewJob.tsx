import { useMemo, useState, type DragEvent } from 'react';
import { call, errorMessage, native, pathForFile } from '../api/client';
import type { Algorithm, Job, Probe, SampleMode } from '../api/types';
import { PageHeader } from '../components/Shell';
import { modeLabel, modeNote } from '../components/video';
import {
  BO, BOS, Button, CopyButton, FV, HashText, INPUT, Icon, Modal, SUBTLE, SURF, T1, T2, TBODY, TH, THEAD,
} from '../components/ui';
import { locale, useT, type T } from '../i18n';
import { baseName, formatBytes, formatNumber } from '../lib/format';
import { href, navigate } from '../router';
import { hashingSettings, useApp } from '../store/app';

type PresetId = 'default' | 'legal' | 'verify' | 'fast' | 'archival' | 'custom';
const PRESETS: Record<Exclude<PresetId, 'custom' | 'default'>, string[]> = {
  legal: ['md5', 'sha1', 'sha256', 'sha512'],
  verify: ['sha256'],
  fast: ['xxh3-128', 'crc32'],
  archival: ['sha256', 'sha3-512', 'blake3'],
};
const CATEGORY_A = ['sha256', 'sha512', 'md5', 'sha1', 'blake3', 'sha3-256', 'sha3-512'];
const CHECKSUMS = ['xxh3-64', 'xxh3-128', 'crc32', 'crc32c'];
const KEYED = ['hmac-sha256', 'hmac-sha512'];
const SIMILARITY = ['tlsh'];
const BLOCK_SIZES = [
  { v: 0, key: 'new.block0', en: 'Disabled (whole file only)' },
  { v: 512, key: 'new.block512', en: '512 B sectors + Merkle tree root' },
  { v: 1 << 20, key: 'new.block1m', en: '1 MB blocks + Merkle tree root' },
  { v: 4 << 20, key: 'new.block4m', en: '4 MB blocks + Merkle tree root' },
  { v: 64 << 20, key: 'new.block64m', en: '64 MB blocks + Merkle tree root' },
];
type OutputFormat = 'none' | 'checksum' | 'csv' | 'json' | 'dfxml' | 'pdf';

function plainName(a: Algorithm, t: T): string {
  return (
    {
      sha256: t('algo.plain.sha256', 'Fingerprint of file contents (SHA-256)'),
      sha512: t('algo.plain.sha512', 'Longer fingerprint (SHA-512)'),
      blake3: t('algo.plain.blake3', 'Very fast fingerprint (BLAKE3)'),
      'sha3-256': t('algo.plain.sha3-256', 'Archival fingerprint (SHA3-256)'),
      'sha3-512': t('algo.plain.sha3-512', 'Long archival fingerprint (SHA3-512)'),
      'xxh3-64': t('algo.plain.xxh3-64', 'Quick check (xxHash3 64-bit)'),
      'xxh3-128': t('algo.plain.xxh3-128', 'Quick check (xxHash3 128-bit)'),
      crc32: t('algo.plain.crc32', 'Simple checksum (CRC32)'),
      crc32c: t('algo.plain.crc32c', 'Simple checksum (CRC32C)'),
      'hmac-sha256': t('algo.plain.hmac-sha256', 'Keyed fingerprint (HMAC-SHA-256)'),
      'hmac-sha512': t('algo.plain.hmac-sha512', 'Keyed fingerprint (HMAC-SHA-512)'),
      tlsh: t('algo.plain.tlsh', 'Similarity hash (TLSH)'),
    }[a.key] ?? `${a.name} (${a.bits}-bit)`
  );
}

function algoHelp(key: string, t: T): string | undefined {
  return {
    sha256: t('help.sha256', 'SHA-256 creates a unique 64-character digital fingerprint. Changing even one bit of a file produces a completely different hash. It is the standard choice for evidence and downloads.'),
    sha512: t('help.sha512', 'SHA-512 is a longer member of the same family as SHA-256 (128 hex characters). Often requested alongside SHA-256 for court submissions.'),
    md5: t('help.md5', 'MD5 is broken for security: different files can be made to share an MD5. Use it only to match older records that list MD5 values.'),
    sha1: t('help.sha1', 'SHA-1 is also broken for security. Use it only for compatibility with older records.'),
    blake3: t('help.blake3', 'BLAKE3 is a modern cryptographic hash that uses every processor core, so it is much faster on large files.'),
    'sha3-256': t('help.sha3', 'SHA-3 is a different design from SHA-2, standardized by NIST in 2015. Keeping both makes long-term archives robust if one family is ever weakened.'),
    'sha3-512': t('help.sha3', 'SHA-3 is a different design from SHA-2, standardized by NIST in 2015. Keeping both makes long-term archives robust if one family is ever weakened.'),
    hmac: t('help.hmac', 'An HMAC combines the file with a secret key. Only someone with the same key can produce the same value, which proves the hash was made by a key holder. The key is never stored or logged.'),
    piecewise: t('help.piecewise', 'Piecewise hashing records a SHA-256 for every block of the file plus a Merkle tree root. If a large image is damaged later, the block hashes show exactly which region changed.'),
    tlsh: t('help.tlsh', 'TLSH summarises how a file\'s bytes are distributed, so files that share most of their content get close values even when they are not identical (an edited document, a patched program). Two TLSH values are compared by distance: 0 means near identical, under 30 very similar, 100 or more unrelated. It needs at least 50 bytes with some variety, and it never proves two files are the same, so it cannot be used to verify files or write checksum files.'),
    checksums: t('help.checksums', 'xxHash3 and CRC are very fast but not secure: they detect accidental corruption, not deliberate tampering.'),
  }[key];
}

function AlgoBadge({ a }: { a: Algorithm }) {
  const t = useT();
  if (a.legacy) return <span className="inline-block mt-xs px-xs rounded-sm bg-warning-container text-on-warning-container font-label text-label-sm">{t('algo.legacy', 'Legacy – compatibility only')}</span>;
  if (a.key === 'blake3') return <span className="inline-block mt-xs px-xs rounded-sm bg-info-container text-on-info-container font-label text-label-sm">{t('algo.fast', 'Ultra-fast • Parallel')}</span>;
  if (a.fipsApproved)
    return (
      <span className="inline-block mt-xs px-xs rounded-sm bg-success-container text-on-success-container font-label text-label-sm">
        {a.key.startsWith('sha3') ? t('algo.fipsArchival', 'FIPS Approved • Archival') : a.key === 'sha512' ? t('algo.fipsHigh', 'FIPS Approved • High Security') : t('algo.fipsStd', 'FIPS Approved • Standard')}
      </span>
    );
  if (a.family === 'fuzzy') return <span className="inline-block mt-xs px-xs rounded-sm bg-info-container text-on-info-container font-label text-label-sm">{t('algo.similarityOnly', 'Similarity only – not for verification')}</span>;
  if (a.family === 'checksum') return <span className={`inline-block mt-xs px-xs rounded-sm ${SUBTLE} ${T2} font-label text-label-sm`}>{t('algo.notSecure', 'Error detection only')}</span>;
  return null;
}

function iconFor(p: Probe): string {
  switch (p.category) {
    case 'folder': return 'folder';
    case 'image': return 'image';
    case 'video': return 'movie';
    case 'audio': return 'audio_file';
    case 'archive': return 'folder_zip';
    case 'disk': return 'hard_drive';
    case 'document': return 'description';
    default: return 'draft';
  }
}

function TextHasher({ algorithms }: { algorithms: Algorithm[] }) {
  const t = useT();
  const [text, setText] = useState('');
  const [algos, setAlgos] = useState<string[]>(() => hashingSettings(useApp.getState().settings).algorithms);
  const [result, setResult] = useState<{ bytes: number; digests: Record<string, string> } | null>(null);
  const [error, setError] = useState('');
  const run = async () => {
    setError('');
    try {
      setResult(await call('hash.text', { text, algorithms: algos }));
    } catch (e) {
      setError(errorMessage(e));
    }
  };
  const usable = algorithms.filter((a) => !a.keyed);
  return (
    <div className="flex flex-col gap-md">
      <label htmlFor="text-input" className={`font-label text-label-md ${T1}`}>{t('new.textLabel', 'Text to hash (encoded as UTF-8, exactly as typed)')}</label>
      <textarea id="text-input" value={text} onChange={(e) => { setText(e.target.value); setResult(null); }} rows={5}
        className={`${INPUT} py-sm font-mono text-mono-sm`} />
      <div className="flex flex-wrap gap-md">
        {usable.map((a) => (
          <label key={a.key} className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}>
            <input type="checkbox" className="text-primary focus:ring-accent" checked={algos.includes(a.key)}
              onChange={(e) => { setAlgos(e.target.checked ? [...algos, a.key] : algos.filter((x) => x !== a.key)); setResult(null); }} />
            {a.name}
          </label>
        ))}
      </div>
      <div><Button kind="primary" icon="tag" disabled={algos.length === 0} onClick={run}>{t('new.hashText', 'Hash Text')}</Button></div>
      {error && <p role="alert" className="font-label text-label-md text-error">{error}</p>}
      {result && (
        <div className={`border ${BO} rounded divide-y divide-light-outline dark:divide-dark-outline`}>
          <div className={`px-md py-sm font-label text-label-sm ${T2}`}>{t('new.textBytes', '{n} bytes (UTF-8)', { n: result.bytes })}</div>
          {Object.entries(result.digests).map(([k, v]) => (
            <div key={k} className="px-md py-sm flex flex-wrap items-center justify-between gap-sm">
              <span className={`font-label text-label-md ${T2} w-32`}>{algorithms.find((a) => a.key === k)?.name ?? k}</span>
              {v ? <><HashText value={v} className="flex-1" /><CopyButton text={v} /></>
                : <span className={`flex-1 font-label text-label-sm ${T2}`}>{t('new.tlshNone', '— TLSH needs at least 50 bytes with some variety.')}</span>}
            </div>
          ))}
        </div>
      )}
    </div>
  );
}

export function NewJob() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const prefs = useApp((s) => s.prefs);
  const setPref = useApp((s) => s.setPref);
  const algorithms = useApp((s) => s.algorithms);
  const toast = useApp((s) => s.toast);
  const [tab, setTab] = useState<'files' | 'text'>('files');
  const [queue, setQueue] = useState<Probe[]>([]);
  const [probing, setProbing] = useState(false);
  const [dragOver, setDragOver] = useState(false);
  const hashing = hashingSettings(useApp((s) => s.settings));
  const [preset, setPreset] = useState<PresetId>('default');
  const [picked, setSelected] = useState<string[]>([]);
  // Until something is changed here, the selection follows Settings.
  const selected = preset === 'default' ? hashing.algorithms : picked;
  const [hmacKey, setHmacKey] = useState('');
  const [hmacHex, setHmacHex] = useState(false);
  const [block, setBlock] = useState(0);
  const [archiveEntries, setArchiveEntries] = useState(true);
  const [useCache, setUseCache] = useState(true);
  const [history, setHistory] = useState(true);
  const [recursive, setRecursive] = useState(true);
  const [include, setInclude] = useState('');
  const [exclude, setExclude] = useState('');
  const [hidden, setHidden] = useState(false);
  const [system, setSystem] = useState(false);
  const [imgPixel, setImgPixel] = useState(false);
  const [imgMeta, setImgMeta] = useState(false);
  const [imgPerceptual, setImgPerceptual] = useState(false);
  const [vidStreams, setVidStreams] = useState(false);
  const [vidFrames, setVidFrames] = useState(false);
  const [vidFingerprint, setVidFingerprint] = useState(false);
  const [vidMode, setVidMode] = useState<SampleMode>('keyframes');
  const [vidInterval, setVidInterval] = useState(1);
  const [output, setOutput] = useState<OutputFormat>('none');
  const [help, setHelp] = useState<string | null>(null);
  const [starting, setStarting] = useState(false);

  const byKey = useMemo(() => new Map(algorithms.map((a) => [a.key, a])), [algorithms]);
  const label = (a: Algorithm) => (prefs.expertTerms ? `${a.name} (${a.bits}-bit)` : plainName(a, t));
  const hasArchives = queue.some((p) => p.category === 'archive' || p.type === 'iso');
  const hasFolders = queue.some((p) => p.isDir);
  const simple = prefs.mode === 'simple';

  const addPaths = async (paths: string[]) => {
    const fresh = paths.filter((p) => p && !queue.some((q) => q.path.toLowerCase() === p.toLowerCase()));
    if (fresh.length === 0) return;
    setProbing(true);
    try {
      const probes = await call<Probe[]>('fs.probe', { paths: fresh });
      setQueue((q) => [...q, ...probes.filter((p) => !q.some((x) => x.path.toLowerCase() === p.path.toLowerCase()))]);
      const bad = probes.filter((p) => !p.exists);
      if (bad.length) toast('error', bad.map((b) => b.error).join(' '));
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setProbing(false);
    }
  };

  const browse = async (kind: 'files' | 'folder') => {
    const paths = await native<string[]>('dialog.open', { kind, multi: true, title: kind === 'folder' ? t('new.pickFolder', 'Choose folders to hash') : t('new.pickFiles', 'Choose files to hash') });
    await addPaths(paths);
  };

  const onDrop = (e: DragEvent) => {
    e.preventDefault();
    setDragOver(false);
    const paths = Array.from(e.dataTransfer.files).map((f) => pathForFile(f)).filter(Boolean);
    void addPaths(paths);
  };

  const choosePreset = (p: Exclude<PresetId, 'custom'>) => {
    setPreset(p);
    if (p !== 'default') setSelected(PRESETS[p]);
  };
  const toggle = (key: string, on: boolean) => {
    setPreset('custom');
    setSelected(on ? [...selected, key] : selected.filter((x) => x !== key));
  };

  const keyedSelected = selected.some((k) => KEYED.includes(k));
  const totalBytes = queue.reduce((n, p) => n + (p.size ?? 0), 0);
  const totalFiles = queue.reduce((n, p) => n + (p.isDir ? p.entries ?? 0 : 1), 0);
  const problems: string[] = [];
  if (queue.length === 0) problems.push(t('new.needFiles', 'Add at least one file or folder.'));
  const imageAny = imgPixel || imgMeta || imgPerceptual;
  const hasImages = queue.some((p) => p.category === 'image' || p.isDir);
  const videoAny = vidStreams || vidFrames || vidFingerprint;
  const onlyVideos = queue.length > 0 && queue.every((p) => p.category === 'video');
  if (selected.length === 0 && block === 0 && !imageAny && !videoAny) problems.push(t('new.needAlgo', 'Select at least one algorithm.'));
  if (keyedSelected && !hmacKey) problems.push(t('new.needKey', 'Enter the HMAC secret key, or clear the HMAC options.'));
  if (keyedSelected && hmacHex && !/^[0-9a-fA-F\s]+$/.test(hmacKey)) problems.push(t('new.keyHex', 'The HMAC key is marked as hexadecimal but contains other characters.'));

  const splitPatterns = (s: string) => s.split(/[\n,;]/).map((x) => x.trim()).filter(Boolean);

  const start = async () => {
    if (problems.length) return;
    setStarting(true);
    try {
      const ordered = algorithms.map((a) => a.key).filter((k) => selected.includes(k));
      const job = await call<Job>('job.start', {
        kind: 'file_hash',
        caseId: prefs.activeCaseId,
        ...(keyedSelected ? { hmacKey: { encoding: hmacHex ? 'hex' : 'utf8', value: hmacKey } } : {}),
        params: {
          inputs: queue.map((p) => p.path),
          algorithms: ordered,
          piecewiseBlockSize: hashing.allowMerkle ? block : 0,
          useCache,
          archiveEntries: hasArchives && archiveEntries,
          compareWithHistory: history,
          walk: { recursive, include: splitPatterns(include), exclude: splitPatterns(exclude), includeHidden: hidden, includeSystem: system },
          ...(imageAny ? { image: { pixel: imgPixel, metadata: imgMeta, perceptual: imgPerceptual } } : {}),
          ...(videoAny ? {
            video: {
              streams: vidStreams, frames: vidFrames, fingerprint: vidFingerprint, thumbnail: vidFrames || vidFingerprint,
              mode: vidMode, ...(vidMode === 'interval' ? { intervalSec: vidInterval } : {}),
            },
          } : {}),
        },
      });
      setHmacKey('');
      navigate('job', job.id, output === 'none' ? undefined : { export: output });
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setStarting(false);
    }
  };

  const checkbox = (key: string) => {
    const a = byKey.get(key);
    if (!a) return null;
    const h = algoHelp(key, t);
    return (
      <label key={key} className={`flex items-start gap-sm p-sm rounded border ${BO} cursor-pointer`}>
        <input type="checkbox" checked={selected.includes(key)} onChange={(e) => toggle(key, e.target.checked)} className="mt-1 text-primary focus:ring-accent" />
        <div className="flex-1">
          <div className="flex items-center gap-xs">
            <span className={`font-label text-label-md ${T1}`}>{label(a)}</span>
            {h && (
              <button type="button" aria-label={t('new.explain', 'Explain {name}', { name: a.name })} onClick={(e) => { e.preventDefault(); setHelp(h); }}
                className={`text-primary dark:text-dark-on-surface hover:underline ${FV} rounded`}>
                <Icon name="help" size={18} />
              </button>
            )}
          </div>
          <AlgoBadge a={a} />
        </div>
      </label>
    );
  };

  const presetCard = (id: Exclude<PresetId, 'custom'>, title: string, text: string) => (
    <label key={id} className={`p-md rounded cursor-pointer flex items-start gap-sm ${preset === id ? 'border-2 border-primary bg-info-container/40 dark:bg-dark-surface-subtle' : `border ${BO} hover:border-primary`}`}>
      <input type="radio" name="preset" value={id} checked={preset === id} onChange={() => choosePreset(id)} className="mt-1 text-primary focus:ring-accent" />
      <div>
        <div className={`font-label text-label-lg ${T1}`}>{title}</div>
        <div className={`font-body text-label-md ${T2} mt-xs`}>{text}</div>
      </div>
    </label>
  );

  const stepClass = (n: number) => {
    const current = queue.length === 0 ? 1 : 2;
    return n === current
      ? 'flex items-center gap-sm p-sm rounded bg-info-container text-on-info-container'
      : `flex items-center gap-sm p-sm rounded ${SUBTLE} ${T1}`;
  };

  return (
    <>
      <PageHeader
        crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.new', 'New Hash Job') }]}
        title={t('nav.new', 'New Hash Job')}
        subtitle={t('new.subtitle', 'Add files, folders, disk images, or archives to compute cryptographic fingerprints.')}
        actions={
          <label className={`inline-flex items-center gap-sm min-h-[44px] px-md rounded bg-light-surface dark:bg-dark-surface border ${BO} cursor-pointer`}>
            <input type="checkbox" checked={prefs.expertTerms} onChange={(e) => setPref('expertTerms', e.target.checked)} className="w-4 h-4 rounded-sm text-primary focus:ring-accent" />
            <span className={`font-label text-label-md ${T1}`}>{t('new.expertTerms', 'Show Expert Terms')}</span>
          </label>
        }
      />

      {simple && (
        <section aria-label={t('new.wizardAria', 'Guided 3-step workflow')} className={`${SURF} p-md`}>
          <ol className="grid grid-cols-1 md:grid-cols-3 gap-md">
            {[t('new.step1', 'Add your files'), t('new.step2', 'Choose your purpose'), t('new.step3', 'Get verified results')].map((s, i) => (
              <li key={i} className={stepClass(i + 1)}>
                <span className={`inline-flex items-center justify-center w-8 h-8 rounded-full font-label text-label-md ${i + 1 === (queue.length === 0 ? 1 : 2) ? 'bg-primary text-on-primary' : `border ${BOS}`}`}>{i + 1}</span>
                <span className="font-label text-label-lg">{s}</span>
              </li>
            ))}
          </ol>
        </section>
      )}

      <section aria-label={t('new.inputAria', 'Select files to hash')} className={`${SURF} p-lg flex flex-col gap-md`}>
        <div className="flex flex-wrap items-center justify-between gap-md">
          <h2 className={`font-headline text-headline-md ${T1}`}>{t('new.inputTitle', '1. Input Files & Folders')}</h2>
          <div role="tablist" aria-label={t('new.inputKind', 'Input type')} className={`inline-flex rounded border ${BO} ${SUBTLE} p-xs`}>
            {(['files', 'text'] as const).map((k) => (
              <button key={k} role="tab" type="button" aria-selected={tab === k} onClick={() => setTab(k)}
                className={`min-h-[36px] px-sm rounded-sm font-label text-label-md ${FV} ${tab === k ? 'bg-primary text-on-primary' : T2}`}>
                {k === 'files' ? t('new.tabFiles', 'Files & Folders') : t('new.tabText', 'Text')}
              </button>
            ))}
          </div>
        </div>

        {tab === 'text' ? (
          <TextHasher algorithms={algorithms} />
        ) : (
          <>
            <div onDragOver={(e) => { e.preventDefault(); setDragOver(true); }} onDragLeave={() => setDragOver(false)} onDrop={onDrop}
              className={`w-full min-h-[140px] border-2 border-dashed rounded p-lg flex flex-col items-center justify-center gap-sm bg-light-surface-subtle/50 dark:bg-dark-surface-subtle/50 transition-colors duration-state-change ${dragOver ? 'border-primary' : `${BOS} hover:border-primary`}`}>
              <Icon name={probing ? 'hourglass_top' : 'cloud_upload'} size={36} className="text-primary dark:text-dark-on-surface" />
              <span className={`font-title text-title-lg ${T1} text-center`}>{t('new.drop', 'Drop files or folders here, or choose them')}</span>
              <span className={`font-body text-label-md ${T2} text-center`}>{t('new.dropHint', 'Any file can be hashed: disk images (.dd, .e01, .vhdx), archives (.zip, .iso), documents, images, and video')}</span>
              <div className="flex flex-wrap gap-sm justify-center mt-xs">
                <Button kind="primary" icon="draft" onClick={() => void browse('files')}>{t('new.addFiles', 'Add Files…')}</Button>
                <Button icon="folder_open" onClick={() => void browse('folder')}>{t('new.addFolder', 'Add Folder…')}</Button>
              </div>
            </div>

            {queue.length > 0 && (
              <div className={`border ${BO} rounded overflow-x-auto`}>
                <table className="w-full text-left border-collapse">
                  <thead className={THEAD}>
                    <tr>
                      <th scope="col" className={TH}>{t('new.colName', 'File Name')}</th>
                      <th scope="col" className={TH}>{t('new.colType', 'Detected Type')}</th>
                      <th scope="col" className={TH}>{t('new.colSize', 'Size')}</th>
                      <th scope="col" className={`${TH} text-right`}>{t('new.colAction', 'Action')}</th>
                    </tr>
                  </thead>
                  <tbody className={TBODY}>
                    {queue.map((p) => (
                      <tr key={p.path}>
                        <td className={`px-md py-sm font-label text-label-md ${T1}`}>
                          <div className="flex items-center gap-sm">
                            <Icon name={iconFor(p)} className="text-primary dark:text-dark-on-surface shrink-0" />
                            <div className="min-w-0">
                              <div className="break-all">{baseName(p.path)}</div>
                              <div className={`font-body text-label-sm ${T2} break-all`}>{p.path}</div>
                            </div>
                          </div>
                        </td>
                        <td className={`px-md py-sm font-body text-label-md ${T2}`}>
                          {p.label}
                          {p.entries != null && (p.isDir
                            ? ` (${t('new.files', '{n} files', { n: formatNumber(p.entries, loc) })}${p.entriesCapped ? '+' : ''})`
                            : ` (${t('new.entries', '{n} entries', { n: formatNumber(p.entries, loc) })}${p.entriesCapped ? '+' : ''})`)}
                          {p.error && <div className="text-error font-label text-label-sm">{p.error}</div>}
                        </td>
                        <td className={`px-md py-sm font-mono text-mono-sm ${T1} tabular-nums whitespace-nowrap`}>{formatBytes(p.size, loc)}{p.isDir && p.entriesCapped ? '+' : ''}</td>
                        <td className="px-md py-sm text-right">
                          <button type="button" aria-label={t('new.removeAria', 'Remove {name}', { name: baseName(p.path) })} onClick={() => setQueue((q) => q.filter((x) => x !== p))}
                            className={`min-h-[44px] px-sm rounded font-label text-label-md text-error hover:bg-error-container ${FV}`}>{t('new.remove', 'Remove')}</button>
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
                <div className={`px-md py-sm ${SUBTLE} border-t ${BO} flex flex-wrap justify-between gap-sm font-label text-label-sm ${T2}`}>
                  <span>{t('new.queueTotal', '{items} items · about {files} files · {bytes}', { items: queue.length, files: formatNumber(totalFiles, loc), bytes: formatBytes(totalBytes, loc) })}</span>
                  <button type="button" onClick={() => setQueue([])} className={`text-error hover:underline ${FV}`}>{t('new.clear', 'Clear all')}</button>
                </div>
              </div>
            )}

            {hasFolders && (
              <details className={`border ${BO} rounded`}>
                <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-label text-label-lg ${T1} cursor-pointer flex items-center gap-sm`}>
                  <Icon name="filter_alt" />{t('new.filters', 'Folder filters')}
                </summary>
                <div className="p-md grid grid-cols-1 md:grid-cols-2 gap-md">
                  <div className="flex flex-col gap-xs">
                    <label htmlFor="inc" className={`font-label text-label-md ${T1}`}>{t('new.include', 'Only include files matching')}</label>
                    <input id="inc" value={include} onChange={(e) => setInclude(e.target.value)} placeholder="*.dd, *.e01, evidence/**/*.jpg" className={`${INPUT} font-mono text-mono-sm`} />
                  </div>
                  <div className="flex flex-col gap-xs">
                    <label htmlFor="exc" className={`font-label text-label-md ${T1}`}>{t('new.exclude', 'Skip files and folders matching')}</label>
                    <input id="exc" value={exclude} onChange={(e) => setExclude(e.target.value)} placeholder="Thumbs.db, *.tmp, $RECYCLE.BIN" className={`${INPUT} font-mono text-mono-sm`} />
                  </div>
                  <p className={`md:col-span-2 font-body text-label-sm ${T2}`}>{t('new.globHelp', 'Separate patterns with commas. * matches within one folder name, ** matches any depth, ? matches one character. Matching ignores case.')}</p>
                  <div className="md:col-span-2 flex flex-wrap gap-md">
                    <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}><input type="checkbox" className="text-primary" checked={recursive} onChange={(e) => setRecursive(e.target.checked)} />{t('new.recursive', 'Include sub-folders')}</label>
                    <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}><input type="checkbox" className="text-primary" checked={hidden} onChange={(e) => setHidden(e.target.checked)} />{t('new.hidden', 'Include hidden files')}</label>
                    <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}><input type="checkbox" className="text-primary" checked={system} onChange={(e) => setSystem(e.target.checked)} />{t('new.system', 'Include system files')}</label>
                  </div>
                </div>
              </details>
            )}
          </>
        )}
      </section>

      {tab === 'files' && (
        <>
          <section aria-label={t('new.presetsAria', 'Purpose presets')} className={`${SURF} p-lg flex flex-col gap-md`}>
            <h2 className={`font-headline text-headline-md ${T1}`}>{t('new.algoHeading', '2. Hashing algorithm')}</h2>
            <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
              {presetCard('default', t('preset.default', 'Default (from Settings)'), hashing.algorithms.map((k) => byKey.get(k)?.name ?? k).join(' + '))}
              {presetCard('legal', t('preset.legal', 'Legal evidence / court submission'), t('preset.legalText', 'MD5 + SHA-1 + SHA-256 + SHA-512, with a PDF report available after hashing'))}
              {presetCard('verify', t('preset.verify', 'Verify a download / file is unchanged'), t('preset.verifyText', 'Standard SHA-256 cryptographic fingerprint'))}
              {presetCard('fast', t('preset.fast', 'Fast check of many files'), t('preset.fastText', 'xxHash3 + CRC32 high-throughput checksums'))}
              {presetCard('archival', t('preset.archival', 'Government archival (long-term)'), t('preset.archivalText', 'SHA-256 + SHA3-512 + BLAKE3'))}
            </div>
            {preset === 'custom' && <p className={`font-label text-label-md ${T2}`}><Icon name="tune" size={18} /> {t('new.custom', 'Custom selection (changed in the algorithm list below)')}</p>}
            {simple && (
              <details className={`border ${BO} rounded`}>
                <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-label text-label-lg ${T1} cursor-pointer`}>
                  {t('new.changeAlgos', 'Change algorithms: {names}', { names: selected.map((k) => byKey.get(k)?.name ?? k).join(', ') || '—' })}
                </summary>
                <div className="p-md grid grid-cols-1 md:grid-cols-2 lg:grid-cols-3 gap-sm">{CATEGORY_A.map(checkbox)}</div>
              </details>
            )}
          </section>

          {!simple && (
            <section aria-label={t('new.expertAria', 'Expert algorithm configuration')} className={`${SURF} p-lg flex flex-col gap-md`}>
              <div>
                <h2 className={`font-headline text-headline-md ${T1}`}>{t('new.algoTitle', 'Algorithm Categories')}</h2>
                <p className={`font-body text-label-md ${T2}`}>{t('new.algoText', 'Every selected algorithm is computed in a single read of each file.')}</p>
              </div>

              <details open className={`border ${BO} rounded`}>
                <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-title text-title-lg ${T1} cursor-pointer flex items-center justify-between`}>
                  <span>{t('new.catA', 'A. Cryptographic File Hashes (Integrity & Evidence)')}</span>
                  <span className={`font-label text-label-sm ${T2}`}>{t('new.selected', '{n} selected', { n: selected.filter((k) => CATEGORY_A.includes(k)).length })}</span>
                </summary>
                <div className="p-md grid grid-cols-1 md:grid-cols-2 lg:grid-cols-3 gap-sm">{CATEGORY_A.map(checkbox)}</div>
              </details>

              <details open={keyedSelected || block > 0 || selected.some((k) => CHECKSUMS.includes(k) || SIMILARITY.includes(k))} className={`border ${BO} rounded`}>
                <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-title text-title-lg ${T1} cursor-pointer flex items-center justify-between`}>
                  <span>{t('new.catBE', 'B–D. Fast Checksums, Keyed HMAC & Piecewise Block Hashing')}</span>
                  <span className={`font-label text-label-sm ${T2}`}>{t('new.selected', '{n} selected', { n: selected.filter((k) => !CATEGORY_A.includes(k)).length + (block ? 1 : 0) })}</span>
                </summary>
                <div className="p-md flex flex-col gap-md">
                  <div>
                    <div className="flex items-center gap-xs mb-xs">
                      <span className={`font-label text-label-md ${T1}`}>{t('new.checksums', 'Fast checksums')}</span>
                      <button type="button" aria-label={t('new.explainChecksums', 'Explain fast checksums')} onClick={() => setHelp(algoHelp('checksums', t)!)} className={`text-primary dark:text-dark-on-surface ${FV} rounded`}><Icon name="help" size={18} /></button>
                    </div>
                    <div className="grid grid-cols-1 md:grid-cols-2 lg:grid-cols-4 gap-sm">{CHECKSUMS.map(checkbox)}</div>
                  </div>
                  <div>
                    <div className={`font-label text-label-md ${T1} mb-xs`}>{t('new.similarity', 'Similarity hash')}</div>
                    <div className="grid grid-cols-1 md:grid-cols-2 gap-sm">{SIMILARITY.map(checkbox)}</div>
                  </div>
                  <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
                    <div className="flex flex-col gap-xs">
                      <div className="flex items-center gap-xs">
                        <label htmlFor="hmac-key" className={`font-label text-label-md ${T1}`}>{t('new.hmacKey', 'HMAC Secret Key (never stored or logged)')}</label>
                        <button type="button" aria-label={t('new.explainHmac', 'Explain HMAC')} onClick={() => setHelp(algoHelp('hmac', t)!)} className={`text-primary dark:text-dark-on-surface ${FV} rounded`}><Icon name="help" size={18} /></button>
                      </div>
                      <input id="hmac-key" type="password" autoComplete="off" value={hmacKey} onChange={(e) => setHmacKey(e.target.value)}
                        placeholder={t('new.hmacPlaceholder', 'Required only for HMAC algorithms')} className={`${INPUT} font-mono text-mono-sm`} />
                      <label className={`inline-flex items-center gap-xs font-label text-label-sm ${T2}`}><input type="checkbox" className="text-primary" checked={hmacHex} onChange={(e) => setHmacHex(e.target.checked)} />{t('new.hmacHex', 'Key is hexadecimal')}</label>
                      <div className="grid grid-cols-1 gap-sm">{KEYED.map(checkbox)}</div>
                    </div>
                    <div className="flex flex-col gap-xs">
                      <div className="flex items-center gap-xs">
                        <label htmlFor="block" className={`font-label text-label-md ${T1}`}>{t('new.block', 'Piecewise Block Size (Disk Images)')}</label>
                        <button type="button" aria-label={t('new.explainPiecewise', 'Explain piecewise hashing')} onClick={() => setHelp(algoHelp('piecewise', t)!)} className={`text-primary dark:text-dark-on-surface ${FV} rounded`}><Icon name="help" size={18} /></button>
                      </div>
                      <select id="block" value={hashing.allowMerkle ? block : 0} disabled={!hashing.allowMerkle} onChange={(e) => { setBlock(Number(e.target.value)); }} className={`${INPUT} font-label text-label-md`}>
                        {BLOCK_SIZES.map((b) => <option key={b.v} value={b.v}>{t(b.key, b.en)}</option>)}
                      </select>
                      {!hashing.allowMerkle && <span className={`font-body text-label-sm ${T2}`}>{t('new.merkleOff', 'Block hashing calculates a Merkle root, which is turned off. You can allow it in Settings → Hashing & reports.')}</span>}
                      {hashing.allowMerkle && block > 0 && <span className={`font-body text-label-sm ${T2}`}>{t('new.blockNote', 'Piecewise hashing always reads the file (the rehash cache is not used).')}</span>}
                    </div>
                  </div>
                </div>
              </details>

              <details open={imageAny || (hasImages && queue.every((p) => p.category === 'image'))} className={`border ${BO} rounded`}>
                <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-title text-title-lg ${T1} cursor-pointer flex items-center justify-between`}>
                  <span>{t('new.catF', 'F. Image Content Hashing (Pixels, Metadata, Similarity)')}</span>
                  <span className={`font-label text-label-sm ${T2}`}>{t('new.selected', '{n} selected', { n: [imgPixel, imgMeta, imgPerceptual].filter(Boolean).length })}</span>
                </summary>
                <div className="p-md flex flex-col gap-sm">
                  <div className="grid grid-cols-1 md:grid-cols-3 gap-sm">
                    {([
                      ['pixel', imgPixel, setImgPixel, t('new.imgPixel', 'Raw pixel hash'), t('new.imgPixelText', 'SHA-256 of the decoded pixels. Equal when two files show exactly the same picture, even if the file format or metadata differs.')],
                      ['metadata', imgMeta, setImgMeta, t('new.imgMeta', 'EXIF / metadata hash'), t('new.imgMetaText', 'SHA-256 of the embedded EXIF, XMP, ICC and text blocks, so metadata edits can be told apart from picture edits.')],
                      ['perceptual', imgPerceptual, setImgPerceptual, t('new.imgPerceptual', 'Perceptual hashes'), t('new.imgPerceptualText', 'pHash, dHash, aHash, wHash and PDQ fingerprints that stay close when an image is resized or recompressed. Used to find similar images.')],
                    ] as const).map(([k, on, set, title, text]) => (
                      <label key={k} className={`flex items-start gap-sm p-sm rounded border ${BO} cursor-pointer`}>
                        <input type="checkbox" checked={on} onChange={(e) => set(e.target.checked)} className="mt-1 text-primary focus:ring-accent" />
                        <div>
                          <div className={`font-label text-label-md ${T1}`}>{title}</div>
                          <div className={`font-body text-label-sm ${T2}`}>{text}</div>
                        </div>
                      </label>
                    ))}
                  </div>
                  <p className={`font-body text-label-sm ${T2}`}>{t('new.imgNote', 'Applies to JPEG, PNG, GIF, BMP, TIFF, WebP, HEIC and AVIF files; other files get only the file hashes. Perceptual hashes are not cryptographic: they show likeness, not identity.')}</p>
                </div>
              </details>

              <details open={videoAny || onlyVideos} className={`border ${BO} rounded`}>
                <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-title text-title-lg ${T1} cursor-pointer flex items-center justify-between`}>
                  <span>{t('new.catG', 'G. Video Content Hashing (Streams, Frames, Fingerprint)')}</span>
                  <span className={`font-label text-label-sm ${T2}`}>{t('new.selected', '{n} selected', { n: [vidStreams, vidFrames, vidFingerprint].filter(Boolean).length })}</span>
                </summary>
                <div className="p-md flex flex-col gap-sm">
                  <div className="grid grid-cols-1 md:grid-cols-3 gap-sm">
                    {([
                      ['streams', vidStreams, setVidStreams, t('new.vidStreams', 'Stream hashes'), t('new.vidStreamsText', 'SHA-256 of each audio and video stream’s packet data. Unchanged when a video is copied into another container without re-encoding.')],
                      ['frames', vidFrames, setVidFrames, t('new.vidFrames', 'Frame hashes'), t('new.vidFramesText', 'SHA-256 of decoded pictures, for the frames chosen below. Equal when two files show exactly the same picture.')],
                      ['fingerprint', vidFingerprint, setVidFingerprint, t('new.vidFingerprint', 'Video fingerprint'), t('new.vidFingerprintText', 'One perceptual hash per second, used to find re-encoded, resized or trimmed copies. Decodes every frame.')],
                    ] as const).map(([k, on, set, title, text]) => (
                      <label key={k} className={`flex items-start gap-sm p-sm rounded border ${BO} cursor-pointer`}>
                        <input type="checkbox" checked={on} onChange={(e) => set(e.target.checked)} className="mt-1 text-primary focus:ring-accent" />
                        <div>
                          <div className={`font-label text-label-md ${T1}`}>{title}</div>
                          <div className={`font-body text-label-sm ${T2}`}>{text}</div>
                        </div>
                      </label>
                    ))}
                  </div>
                  {vidFrames && (
                    <div className="grid grid-cols-1 md:grid-cols-2 gap-sm">
                      <div className="flex flex-col gap-xs">
                        <label htmlFor="vid-mode" className={`font-label text-label-md ${T1}`}>{t('vid.modeLabel', 'Frames to hash')}</label>
                        <select id="vid-mode" value={vidMode} onChange={(e) => setVidMode(e.target.value as SampleMode)} className={`${INPUT} font-label text-label-md`}>
                          {(['keyframes', 'scene', 'interval', 'all'] as SampleMode[]).map((m) => <option key={m} value={m}>{modeLabel(m, t)}</option>)}
                        </select>
                        <span className={`font-body text-label-sm ${T2}`}>{modeNote(vidMode, t)}</span>
                      </div>
                      {vidMode === 'interval' && (
                        <div className="flex flex-col gap-xs">
                          <label htmlFor="vid-interval" className={`font-label text-label-md ${T1}`}>{t('vid.intervalLabel', 'Interval (seconds)')}</label>
                          <input id="vid-interval" type="number" min={0.04} max={3600} step={0.5} value={vidInterval} className={`${INPUT} font-mono`}
                            onChange={(e) => setVidInterval(Math.min(3600, Math.max(0.04, Number(e.target.value) || 1)))} />
                        </div>
                      )}
                    </div>
                  )}
                  <p className={`font-body text-label-sm ${T2}`}>{t('new.vidNote', 'Applies to MP4, MOV, MKV, WebM, AVI, MPEG-TS and other video files; other files get only the file hashes. Decoding takes longer than hashing the file.')}</p>
                </div>
              </details>

              {hasArchives && (
                <details open className={`border ${BO} rounded`}>
                  <summary className={`min-h-[44px] px-md py-sm ${SUBTLE} font-title text-title-lg ${T1} cursor-pointer`}>
                    {t('new.catH', 'H. Archive Hashing (active for {names})', { names: queue.filter((p) => p.category === 'archive' || p.type === 'iso').map((p) => baseName(p.path)).slice(0, 3).join(', ') })}
                  </summary>
                  <div className="p-md">
                    <label className="flex items-start gap-sm">
                      <input type="checkbox" checked={archiveEntries} onChange={(e) => setArchiveEntries(e.target.checked)} className="mt-1 text-primary" />
                      <div>
                        <div className={`font-label text-label-md ${T1}`}>{t('new.archiveEntries', 'In-Memory Archive Entries')}</div>
                        <div className={`font-body text-label-sm ${T2}`}>{t('new.archiveEntriesText', 'Also hash every entry inside ZIP, ISO, TAR, 7z and CAB files, without extracting them to disk')}</div>
                      </div>
                    </label>
                  </div>
                </details>
              )}

              <div className={`flex flex-wrap gap-md pt-sm border-t ${BO}`}>
                <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`} title={t('new.cacheTitle', 'Skip re-reading files whose path, size and modified time are unchanged since they were last hashed')}>
                  <input type="checkbox" className="text-primary" checked={useCache} onChange={(e) => setUseCache(e.target.checked)} />{t('new.useCache', 'Reuse results for unchanged files')}
                </label>
                <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}>
                  <input type="checkbox" className="text-primary" checked={history} onChange={(e) => setHistory(e.target.checked)} />{t('new.history', 'Compare with earlier hashes of the same files')}
                </label>
              </div>
            </section>
          )}

          <div className="flex flex-wrap items-center justify-between gap-md pt-sm">
            <div className={`flex items-center gap-sm font-label text-label-md ${T2}`}>
              <label htmlFor="output">{t('new.output', 'Output format:')}</label>
              <select id="output" value={output} onChange={(e) => setOutput(e.target.value as OutputFormat)} className={`${INPUT} px-sm`}>
                <option value="none">{t('new.outNone', 'Results Table')}</option>
                <option value="checksum">{t('new.outChecksum', 'Results Table + checksum file (.sha256)')}</option>
                <option value="csv">{t('new.outCsv', 'Results Table + CSV')}</option>
                <option value="json">{t('new.outJson', 'Results Table + JSON')}</option>
                <option value="dfxml">{t('new.outDfxml', 'Results Table + DFXML')}</option>
                <option value="pdf">{t('new.outPdf', 'Results Table + PDF Report')}</option>
              </select>
            </div>
            <div className="flex flex-col items-end gap-xs">
              {problems.length > 0 && queue.length > 0 && <span className="font-label text-label-sm text-error">{problems[0]}</span>}
              <Button kind="primary" size="lg" icon="play_arrow" disabled={problems.length > 0 || starting || probing} onClick={start}>{t('new.start', 'Start Hashing')}</Button>
            </div>
          </div>
        </>
      )}

      {help && (
        <Modal title={t('new.helpTitle', 'Plain-Language Explanation')} onClose={() => setHelp(null)}>
          <p className={`font-body text-body-md ${T2}`}>{help}</p>
        </Modal>
      )}
    </>
  );
}
