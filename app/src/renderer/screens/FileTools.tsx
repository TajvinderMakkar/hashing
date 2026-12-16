// File Tools: metadata, documents, archives, analysis, extra hashes and traceable reports.
// The work runs in the main process (src/main/filetools); this screen lists files and shows results.
import { useCallback, useEffect, useMemo, useRef, useState, type ReactNode } from 'react';
import { errorMessage, native, pathForFile } from '../api/client';
import { PageHeader } from '../components/Shell';
import { Alert, Button, Card, CopyButton, EmptyState, Field, INPUT, Modal, Pager, ProgressBar, T1, T2, BO, SUBTLE, FV, HOVER } from '../components/ui';
import { useT } from '../i18n';
import { href } from '../router';
import { hashingSettings, useApp } from '../store/app';

interface Listing { files: { name: string; size: number }[]; capped: boolean }
interface Result {
  title: string;
  summary: string;
  totalRows: number;
  rows: { name: string; error?: string; lines: [string, string][] }[];
  saves: string[];
}
interface Info { mac: string; gpu: boolean; ffmpeg: boolean }

const ALGOS = [
  ['md5', 'MD5'], ['sha1', 'SHA-1'], ['sha256', 'SHA-256'], ['sha384', 'SHA-384'], ['sha512', 'SHA-512'],
  ['sha3', 'SHA3-256'], ['blake3', 'BLAKE3'], ['crc32', 'CRC32'], ['xxh32', 'xxHash32'],
] as const;
const HMAC_ALGOS = ALGOS.filter(([k]) => !['blake3', 'crc32', 'xxh32'].includes(k));

const TYPES: Record<string, RegExp> = {
  images: /\.(jpe?g|png|gif|bmp|webp|tiff?|heic|avif|ico)$/i,
  videos: /\.(mp4|mov|avi|mkv|webm|mpe?g|ts|wmv|asf|flv|3gp|m4v|dav|h264|h265)$/i,
  docs: /\.(pdf|docx|xlsx|pptx|odt|ods|odp|rtf|txt|csv|log|md)$/i,
  archives: /\.(zip|rar|7z|tar|gz|tgz|iso|bz2|xz)$/i,
};

const size = (n: number) => {
  if (n < 1024) return `${n} B`;
  const units = ['KB', 'MB', 'GB', 'TB'];
  let v = n / 1024, i = 0;
  while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
  return `${v.toFixed(1)} ${units[i]}`;
};

const PAGE = 200;

// Kept while the app is open, so leaving the screen and coming back does not lose the choice.
let remembered: { selected: Set<number>; result: Result | null } = { selected: new Set(), result: null };

export function FileTools() {
  const t = useT();
  const toast = useApp((s) => s.toast);
  const [listing, setListing] = useState<Listing>({ files: [], capped: false });
  const [selected, setSelected] = useState<Set<number>>(remembered.selected);
  const [result, setResult] = useState<Result | null>(remembered.result);
  const [info, setInfo] = useState<Info | null>(null);
  const [search, setSearch] = useState('');
  const [type, setType] = useState('all');
  const [offset, setOffset] = useState(0);
  const [busy, setBusy] = useState(false);
  const [progress, setProgress] = useState({ label: '', value: 0 });
  const settings = useApp((s) => s.settings);
  const hashing = hashingSettings(settings);
  // Until a chip is clicked, the selection follows Settings.
  const [picked, setAlgos] = useState<string[] | null>(null);
  const defaults = hashing.algorithms.map((k) => (k === 'sha3-256' ? 'sha3' : k));
  const algoKey = (picked ?? defaults).join(',');
  const algos = useMemo(() => (algoKey ? algoKey.split(',') : []), [algoKey]);
  const [rounds, setRounds] = useState(1);
  const [engine, setEngine] = useState<'cpu' | 'gpu'>('cpu');
  const [dialog, setDialog] = useState<null | 'hmac' | 'verify' | 'text' | 'keys'>(null);
  const searchRef = useRef<HTMLInputElement>(null);

  useEffect(() => {
    void native<Listing>('tools.list').then(setListing);
    void native<Info>('tools.info').then(setInfo);
  }, []);
  useEffect(() => {
    remembered = { selected, result };
  }, [selected, result]);
  useEffect(() => {
    if (!busy) return;
    const timer = setInterval(() => {
      void native<{ running: boolean; label?: string; value?: number }>('tools.status').then((s) => {
        if (s.running) setProgress({ label: s.label ?? '', value: s.value ?? 0 });
      });
    }, 300);
    return () => clearInterval(timer);
  }, [busy]);

  const addPaths = useCallback(async (paths: string[]) => {
    if (!paths.length) return;
    setBusy(true);
    setProgress({ label: '', value: 0 });
    try {
      const before = (await native<Listing>('tools.list')).files.length;
      const l = await native<Listing>('tools.add', { paths });
      setListing(l);
      setSelected((old) => {
        const next = new Set(old);
        for (let i = before; i < l.files.length; i++) next.add(i);
        return next;
      });
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setBusy(false);
    }
  }, [toast]);

  const browse = useCallback(async (kind: 'files' | 'folder') => {
    try {
      await addPaths(await native<string[]>('dialog.open', { kind, multi: true }));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  }, [addPaths, toast]);

  const run = useCallback(async (action: string, options: object = {}) => {
    if (busy) return;
    const indexes = [...selected].sort((a, b) => a - b);
    if (!indexes.length) {
      toast('error', t('tools.selectFirst', 'Add files and select at least one.'));
      return;
    }
    setBusy(true);
    setProgress({ label: '', value: 0 });
    try {
      const r = await native<Result | null>('tools.run', { action, indexes, options });
      if (r) setResult(r);
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setBusy(false);
    }
  }, [busy, selected, toast, t]);

  const hashNow = useCallback(() => {
    if (!algos.length) return toast('error', t('tools.pickAlgo', 'Choose at least one algorithm.'));
    void run('hash', { algorithms: algos, rounds, engine });
  }, [algos, rounds, engine, run, toast, t]);

  const save = async (kind: string) => {
    try {
      const saved = await native<{ path: string } | null>('tools.save', { kind });
      if (saved) toast('success', t('tools.saved', 'Saved: {path}', { path: saved.path }));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };

  const trace = async () => {
    try {
      const r = await native<Result | null>('tools.trace');
      if (r) setResult(r);
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };

  const visible = useMemo(() => {
    const q = search.trim().toLowerCase();
    const out: number[] = [];
    listing.files.forEach((f, i) => {
      if (q && !f.name.toLowerCase().includes(q)) return;
      if (type !== 'all' && !TYPES[type]!.test(f.name)) return;
      out.push(i);
    });
    return out;
  }, [listing, search, type]);

  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (dialog) return;
      const typing = (e.target as HTMLElement)?.closest?.('input:not([type=checkbox]), textarea, select');
      const key = e.key.toLowerCase();
      if (e.ctrlKey && key === 'o') {
        e.preventDefault();
        if (!busy) void browse(e.shiftKey ? 'folder' : 'files');
      } else if (e.ctrlKey && e.key === 'Enter') {
        e.preventDefault();
        hashNow();
      } else if (e.key === 'Escape' && busy) {
        void native('tools.cancel');
      } else if (typing) {
        return;
      } else if (e.ctrlKey && key === 'a') {
        e.preventDefault();
        setSelected(new Set([...selected, ...visible]));
      } else if (e.key === '/') {
        e.preventDefault();
        searchRef.current?.focus();
      } else if (e.key === '?') {
        setDialog('keys');
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [dialog, busy, browse, hashNow, selected, visible]);

  const closeDialog = useCallback(() => setDialog(null), []);
  const toggle = (i: number) => {
    const next = new Set(selected);
    if (!next.delete(i)) next.add(i);
    setSelected(next);
  };
  const clear = async () => {
    try {
      setListing(await native<Listing>('tools.clear'));
      setSelected(new Set());
      setResult(null);
      setOffset(0);
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };

  const off = busy || selected.size === 0;
  const action = (name: string, label: string, icon: string, options: object = {}) => (
    <Button icon={icon} disabled={off} onClick={() => void run(name, options)}>{label}</Button>
  );
  const group = (title: string, children: ReactNode) => (
    <div className="flex flex-col gap-sm">
      <h3 className={`font-label text-label-md ${T2}`}>{title}</h3>
      <div className="flex flex-wrap gap-sm">{children}</div>
    </div>
  );
  const chip = (active: boolean) =>
    `min-h-[36px] px-sm rounded border ${BO} font-label text-label-md ${FV} ${active ? 'bg-primary text-on-primary' : `${T1} ${HOVER}`}`;
  const saveLabels: Record<string, string> = {
    csv: t('tools.saveCsv', 'Save CSV'),
    json: t('tools.saveJson', 'Save JSON'),
    pdf: t('tools.savePdf', 'Save PDF'),
    html: t('tools.saveHtml', 'Save HTML'),
    tree: t('tools.saveTree', 'Save tree (JSON)'),
    chain: t('tools.saveChain', 'Save chain (JSON)'),
    text: t('tools.saveText', 'Save text'),
  };
  const typeLabels: Record<string, string> = {
    all: t('tools.typeAll', 'All'),
    images: t('tools.typeImages', 'Images'),
    videos: t('tools.typeVideos', 'Videos'),
    docs: t('tools.typeDocs', 'Docs'),
    archives: t('tools.typeArchives', 'Archives'),
  };

  return (
    <div className="flex flex-col gap-lg"
      onDragOver={(e) => e.preventDefault()}
      onDrop={(e) => {
        e.preventDefault();
        if (!busy) void addPaths([...e.dataTransfer.files].map(pathForFile).filter(Boolean));
      }}>
      <PageHeader
        crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.tools', 'File Tools') }]}
        title={t('nav.tools', 'File Tools')}
        subtitle={t('tools.subtitle', 'File details and metadata, documents, archives, extra hash algorithms and traceable reports.')}
        actions={<>
          <Button icon="text_fields" onClick={() => setDialog('text')}>{t('tools.textHash', 'Text / password hash')}</Button>
          <Button icon="policy" disabled={busy} onClick={() => void trace()}>{t('tools.trace', 'Trace report')}</Button>
          <Button icon="keyboard" onClick={() => setDialog('keys')}>{t('tools.shortcuts', 'Shortcuts')}</Button>
        </>}
      />

      <Card label={t('tools.files', 'Files')}>
        <div className="flex flex-wrap items-center gap-sm">
          <Button kind="primary" icon="note_add" disabled={busy} onClick={() => void browse('files')}>{t('tools.addFiles', 'Add files')}</Button>
          <Button icon="create_new_folder" disabled={busy} onClick={() => void browse('folder')}>{t('tools.addFolder', 'Add folder')}</Button>
          {listing.files.length > 0 && <>
            <Button icon="select_all" onClick={() => setSelected(new Set([...selected, ...visible]))}>{t('tools.selectAll', 'Select all')}</Button>
            <Button icon="deselect" onClick={() => setSelected(new Set())}>{t('tools.selectNone', 'Select none')}</Button>
            <Button icon="delete_sweep" disabled={busy} onClick={() => void clear()}>{t('tools.clearList', 'Clear list')}</Button>
          </>}
        </div>
        {listing.files.length === 0 ? (
          <EmptyState icon="upload_file" text={t('tools.empty', 'Add files or a folder, or drop them here. Sub-folders are included.')} />
        ) : <>
          <div className="flex flex-wrap items-center gap-sm">
            <input ref={searchRef} type="search" value={search} onChange={(e) => { setSearch(e.target.value); setOffset(0); }}
              aria-label={t('tools.search', 'Search files')} placeholder={t('tools.search', 'Search files')} className={`${INPUT} flex-1 min-w-[200px]`} />
            {Object.keys(typeLabels).map((k) => (
              <button key={k} type="button" aria-pressed={type === k} className={chip(type === k)} onClick={() => { setType(k); setOffset(0); }}>{typeLabels[k]}</button>
            ))}
          </div>
          <ul className={`max-h-64 overflow-y-auto rounded border ${BO} divide-y divide-light-outline dark:divide-dark-outline`}>
            {visible.slice(offset, offset + PAGE).map((i) => (
              <li key={i}>
                <label className={`flex items-center gap-sm px-sm min-h-[36px] ${HOVER}`}>
                  <input type="checkbox" checked={selected.has(i)} onChange={() => toggle(i)} />
                  <span className={`flex-1 break-all font-body text-label-md ${T1}`}>{listing.files[i]!.name}</span>
                  <span className={`font-label text-label-sm tabular-nums ${T2}`}>{size(listing.files[i]!.size)}</span>
                </label>
              </li>
            ))}
          </ul>
          <Pager offset={offset} limit={PAGE} total={visible.length} onChange={setOffset} />
          <p className={`font-label text-label-sm ${T2}`}>{t('tools.selectedCount', '{n} of {total} files selected', { n: selected.size, total: listing.files.length })}</p>
          {listing.capped && <Alert tone="warning" icon="warning" title={t('tools.capped', 'Only the first 200,000 files were listed.')} />}
        </>}
      </Card>

      <Card label={t('tools.actions', 'Actions')}>
        {group(t('tools.groupAlgos', 'Hashing algorithms'), ALGOS.map(([k, label]) => (
          <button key={k} type="button" aria-pressed={algos.includes(k)} className={chip(algos.includes(k))}
            onClick={() => setAlgos(algos.includes(k) ? algos.filter((a) => a !== k) : [...algos, k])}>{label}</button>
        )))}
        <div className="flex flex-wrap items-end gap-md">
          <Field label={t('tools.rounds', 'Rounds')} htmlFor="tools-rounds">
            <select id="tools-rounds" className={INPUT} value={rounds} onChange={(e) => setRounds(Number(e.target.value))}>
              <option value={1}>1</option>
              <option value={100}>100</option>
              <option value={1000}>1000</option>
            </select>
          </Field>
          <Field label={t('tools.engine', 'Engine')} htmlFor="tools-engine">
            <select id="tools-engine" className={INPUT} value={engine} onChange={(e) => setEngine(e.target.value as 'cpu' | 'gpu')}>
              <option value="cpu">CPU</option>
              {info?.gpu && <option value="gpu">{t('tools.gpu', 'NVIDIA GPU (MD5, SHA-1, SHA-256, SHA3-256)')}</option>}
            </select>
          </Field>
          <Button kind="primary" size="lg" icon="tag" disabled={off || !algos.length} onClick={hashNow}>{t('tools.hash', 'Hash')}</Button>
        </div>
        {group(t('tools.groupMore', 'More hashing'), <>
          <Button icon="key" disabled={off} onClick={() => setDialog('hmac')}>{t('tools.hmac', 'HMAC with key / salt')}</Button>
          <Button icon="fact_check" disabled={off} onClick={() => setDialog('verify')}>{t('tools.verify', 'Verify pasted checksums')}</Button>
          <Button icon="account_tree" disabled={off || !hashing.allowMerkle} onClick={() => void run('merkle')}>{t('tools.merkle', 'Merkle tree')}</Button>
        </>)}
        {group(t('tools.groupDetails', 'Details'), <>
          {action('details', t('tools.details', 'File details'), 'info')}
          {action('details', t('tools.fullMeta', 'Full metadata'), 'data_object', { full: true })}
        </>)}
        {group(t('tools.groupMedia', 'Images and videos'), <>
          {action('image-meta', t('tools.imageMeta', 'Image EXIF data'), 'image')}
          {action('video-meta', t('tools.videoMeta', 'Video metadata'), 'movie')}
          {action('video-frames', t('tools.videoFrames', 'Hash all video frames'), 'burst_mode')}
        </>)}
        {info && !info.ffmpeg && <p className={`font-body text-label-sm ${T2}`}>{t('tools.noFfmpeg', 'Video metadata and all-frame hashing need FFmpeg and FFprobe installed on this computer.')}</p>}
        {group(t('tools.groupDocs', 'Documents'), <>
          {action('doc-text', t('tools.docText', 'Extract text'), 'article')}
          {action('doc-meta', t('tools.docMeta', 'Document metadata'), 'badge')}
          {action('doc-pages', t('tools.docPages', 'Hash per page'), 'auto_stories')}
        </>)}
        {group(t('tools.groupArchives', 'Archives'), <>
          {action('archive-list', t('tools.archiveList', 'List contents'), 'list')}
          {action('archive-hash', t('tools.archiveHash', 'Hash each file inside'), 'folder_zip')}
          {action('archive-verify', t('tools.archiveVerify', 'Verify archive integrity'), 'health_and_safety')}
        </>)}
        {group(t('tools.groupAnalyze', 'Analyze'), <>
          {action('compare', t('tools.compare', 'Compare byte by byte'), 'difference')}
          {action('duplicates', t('tools.duplicates', 'Find duplicate files'), 'file_copy')}
          {action('signature', t('tools.signature', 'File signature'), 'fingerprint')}
          {action('entropy', t('tools.entropy', 'Entropy'), 'scatter_plot')}
        </>)}
        {group(t('tools.groupExport', 'Export and reports'), <>
          {action('report', t('tools.report', 'PDF / HTML report'), 'picture_as_pdf', { algorithms: algos.length ? algos : defaults, rounds })}
          {action('json', t('tools.json', 'Export JSON'), 'code', { algorithms: algos.length ? algos : defaults, rounds })}
          {action('chain', t('tools.chain', 'Create audit chain'), 'link')}
          {action('chain-verify', t('tools.chainVerify', 'Verify a saved audit chain'), 'verified')}
        </>)}
        <p className={`font-body text-label-sm ${T2}`}>
          {hashing.reportMetadata ? t('tools.metaOn', 'Reports include file metadata.') : t('tools.metaOff', 'Reports do not include file metadata.')}{' '}
          {hashing.allowMerkle ? t('tools.merkleOn', 'Merkle root is allowed.') : t('tools.merkleOff', 'Merkle root is off.')}{' '}
          <a className="underline" href={href('settings')}>{t('tools.changeInSettings', 'Change in Settings')}</a>
        </p>
        {info && <p className={`font-label text-label-sm ${T2}`}>{t('tools.mac', 'Reports carry this computer’s MAC address: {mac}', { mac: info.mac })}</p>}
      </Card>

      {busy && (
        <Card label={t('tools.working', 'Working…')}>
          <div className="flex items-center justify-between gap-md">
            <span className={`font-body text-body-md ${T1} break-all`}>{progress.label || t('tools.working', 'Working…')}</span>
            <Button kind="danger" icon="cancel" onClick={() => void native('tools.cancel')}>{t('tools.cancel', 'Cancel')}</Button>
          </div>
          <ProgressBar value={progress.value} label={t('tools.working', 'Working…')} />
        </Card>
      )}

      {result && !busy && (
        <Card label={t('tools.results', 'Results')}>
          <div className="flex flex-wrap items-center justify-between gap-sm">
            <div>
              <h2 className={`font-headline text-headline-md ${T1}`}>{result.title}</h2>
              <p className={`font-body text-body-md ${T2}`}>{result.summary}</p>
            </div>
            <div className="flex flex-wrap gap-sm">
              <CopyButton text={result.rows.map((r) => [r.name, ...(r.error ? [`  Error: ${r.error}`] : []), ...r.lines.map(([k, v]) => `  ${k}: ${v}`)].join('\n')).join('\n\n')} />
              {result.saves.map((k) => <Button key={k} icon="save" onClick={() => void save(k)}>{saveLabels[k]}</Button>)}
            </div>
          </div>
          {result.totalRows > result.rows.length && (
            <p className={`font-body text-label-sm ${T2}`}>{t('tools.truncated', 'Showing the first {n} of {total} results. Save CSV for all of them.', { n: result.rows.length, total: result.totalRows })}</p>
          )}
          <div className="flex flex-col gap-sm">
            {result.rows.map((r, n) => (
              <div key={n} className={`rounded border ${BO} ${SUBTLE} p-sm`}>
                <div className={`font-label text-label-md ${T1} break-all`}>{r.name}</div>
                {r.error && <div className="font-body text-label-md text-error break-all">{r.error}</div>}
                <dl className="mt-xs flex flex-col gap-xs">
                  {r.lines.map(([k, v], i) => (
                    <div key={i} className="grid grid-cols-[minmax(120px,220px)_1fr] gap-sm">
                      <dt className={`font-label text-label-sm ${T2} break-all`}>{k}</dt>
                      <dd className={`font-mono text-mono-sm ${T1} break-all whitespace-pre-wrap max-h-48 overflow-y-auto`}>{v}</dd>
                    </div>
                  ))}
                </dl>
              </div>
            ))}
          </div>
        </Card>
      )}

      {dialog === 'hmac' && <HmacDialog onClose={closeDialog} onRun={(key, hmacAlgorithm) => { setDialog(null); void run('hmac', { key, hmacAlgorithm }); }} />}
      {dialog === 'verify' && <VerifyDialog onClose={closeDialog} onRun={(text) => { setDialog(null); void run('verify', { text }); }} />}
      {dialog === 'text' && <TextDialog onClose={closeDialog} />}
      {dialog === 'keys' && (
        <Modal title={t('tools.shortcuts', 'Shortcuts')} onClose={closeDialog}>
          <dl className={`grid grid-cols-[auto_1fr] gap-sm font-body text-body-md ${T1}`}>
            {[
              ['Ctrl + O', t('tools.addFiles', 'Add files')], ['Ctrl + Shift + O', t('tools.addFolder', 'Add folder')],
              ['Ctrl + A', t('tools.selectAll', 'Select all')], ['/', t('tools.search', 'Search files')],
              ['Ctrl + Enter', t('tools.hash', 'Hash')], ['Esc', t('tools.cancel', 'Cancel')], ['?', t('tools.shortcuts', 'Shortcuts')],
            ].map(([k, label]) => (
              <div key={k} className="contents"><dt className="font-mono text-mono-sm">{k}</dt><dd>{label}</dd></div>
            ))}
          </dl>
        </Modal>
      )}
    </div>
  );
}

function HmacDialog({ onClose, onRun }: { onClose: () => void; onRun: (key: string, algorithm: string) => void }) {
  const t = useT();
  const [key, setKey] = useState('');
  const [algo, setAlgo] = useState('sha256');
  return (
    <Modal title={t('tools.hmac', 'HMAC with key / salt')} onClose={onClose}
      footer={<Button kind="primary" disabled={!key} onClick={() => onRun(key, algo)}>{t('tools.hash', 'Hash')}</Button>}>
      <Field label={t('tools.key', 'Secret key or salt')} htmlFor="tools-key">
        <input id="tools-key" className={INPUT} value={key} autoComplete="off" onChange={(e) => setKey(e.target.value)} />
      </Field>
      <Field label={t('tools.algorithm', 'Algorithm')} htmlFor="tools-hmac-algo">
        <select id="tools-hmac-algo" className={INPUT} value={algo} onChange={(e) => setAlgo(e.target.value)}>
          {HMAC_ALGOS.map(([k, label]) => <option key={k} value={k}>HMAC-{label}</option>)}
        </select>
      </Field>
    </Modal>
  );
}

function VerifyDialog({ onClose, onRun }: { onClose: () => void; onRun: (text: string) => void }) {
  const t = useT();
  const [text, setText] = useState('');
  return (
    <Modal wide title={t('tools.verify', 'Verify pasted checksums')} onClose={onClose}
      footer={<Button kind="primary" disabled={!text.trim()} onClick={() => onRun(text)}>{t('tools.verifyRun', 'Verify')}</Button>}>
      <Field label={t('tools.verifyLabel', 'Paste a hash or a checksum list')} htmlFor="tools-verify" hint={t('tools.verifyHint', 'For example SHA256SUMS or .md5 contents. The algorithm is detected from the length.')}>
        <textarea id="tools-verify" className={`${INPUT} py-sm font-mono text-mono-sm`} rows={8} spellCheck={false} value={text} onChange={(e) => setText(e.target.value)} />
      </Field>
    </Modal>
  );
}

function TextDialog({ onClose }: { onClose: () => void }) {
  const t = useT();
  const toast = useApp((s) => s.toast);
  const [text, setText] = useState('');
  const [algo, setAlgo] = useState('sha256');
  const [rounds, setRounds] = useState(1);
  const [hmac, setHmac] = useState(false);
  const [key, setKey] = useState('');
  const [hash, setHash] = useState('');
  const go = async () => {
    try {
      setHash(await native<string>('tools.text', { text, algorithm: algo, rounds, ...(hmac ? { key } : {}) }));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  return (
    <Modal wide title={t('tools.textHash', 'Text / password hash')} onClose={onClose}
      footer={<Button kind="primary" disabled={hmac && !key} onClick={() => void go()}>{t('tools.hash', 'Hash')}</Button>}>
      <Field label={t('tools.textLabel', 'Text or password')} htmlFor="tools-text">
        <textarea id="tools-text" className={`${INPUT} py-sm`} rows={4} value={text} onChange={(e) => { setText(e.target.value); setHash(''); }} />
      </Field>
      <div className="flex flex-wrap gap-md">
        <Field label={t('tools.algorithm', 'Algorithm')} htmlFor="tools-text-algo">
          <select id="tools-text-algo" className={INPUT} value={algo} onChange={(e) => { setAlgo(e.target.value); setHash(''); }}>
            {(hmac ? HMAC_ALGOS : ALGOS).map(([k, label]) => <option key={k} value={k}>{label}</option>)}
          </select>
        </Field>
        {!hmac && (
          <Field label={t('tools.rounds', 'Rounds')} htmlFor="tools-text-rounds">
            <input id="tools-text-rounds" className={INPUT} type="number" min={1} max={1000000} value={rounds}
              onChange={(e) => { setRounds(Math.min(1000000, Math.max(1, Math.floor(Number(e.target.value)) || 1))); setHash(''); }} />
          </Field>
        )}
      </div>
      <label className={`flex items-center gap-sm font-body text-label-md ${T1}`}>
        <input type="checkbox" checked={hmac} onChange={(e) => { setHmac(e.target.checked); setRounds(1); setHash(''); if (!HMAC_ALGOS.some(([k]) => k === algo)) setAlgo('sha256'); }} />
        {t('tools.hmacMode', 'HMAC mode')}
      </label>
      {hmac && (
        <Field label={t('tools.key', 'Secret key or salt')} htmlFor="tools-text-key">
          <input id="tools-text-key" className={INPUT} value={key} autoComplete="off" onChange={(e) => { setKey(e.target.value); setHash(''); }} />
        </Field>
      )}
      {hash && (
        <div className={`flex flex-wrap items-center gap-sm rounded border ${BO} ${SUBTLE} p-sm`}>
          <code className={`flex-1 font-mono text-mono-sm break-all ${T1}`}>{hash}</code>
          <CopyButton text={hash} />
        </div>
      )}
    </Modal>
  );
}
