// Image Analysis: scan folders for images, browse exact and similar duplicate groups, and look up one image.
import { useEffect, useMemo, useState } from 'react';
import { call, errorMessage, native } from '../api/client';
import type { Job, SimilarityAlgo, SimilarityGroups, SimilarityQuery, SimilarMember } from '../api/types';
import { PageHeader } from '../components/Shell';
import { BITS, DEFAULT_THRESHOLD, PERCEPTUAL, Thumb, algoLabel, algoNote } from '../components/image';
import { Alert, BO, Badge, Button, EmptyState, FV, INPUT, Icon, Pager, ProgressBar, SUBTLE, SURF, T1, T2 } from '../components/ui';
import { locale, useT } from '../i18n';
import { baseName, formatNumber, utcString } from '../lib/format';
import { href, navigate } from '../router';
import { useApp } from '../store/app';

const GROUP_PAGE = 20;
type ScopeKind = 'job' | 'case' | 'all';

function Member({ m, showDistance }: { m: SimilarMember; showDistance: boolean }) {
  const t = useT();
  const toast = useApp((s) => s.toast);
  const name = baseName(m.path);
  return (
    <li className={`flex flex-col gap-xs p-sm rounded border ${BO} w-[176px]`}>
      <Thumb hex={m.thumbnail} alt={name} size={160} />
      <span className={`font-label text-label-sm ${T1} break-all`} title={m.path}>{name}</span>
      <span className={`font-body text-label-sm ${T2} tabular-nums`}>{m.format.toUpperCase()} · {m.width} × {m.height}</span>
      {showDistance && (
        <Badge tone={m.distance === 0 ? 'success' : 'info'}>{m.distance === 0 ? t('img.distZero', 'Distance 0') : t('img.dist', 'Distance {n}', { n: m.distance })}</Badge>
      )}
      <div className="flex gap-xs">
        <button type="button" title={t('img.reveal', 'Show in folder')} aria-label={t('img.revealAria', 'Show {name} in folder', { name })}
          onClick={() => void native('shell.showItem', { path: m.path }).catch((e) => toast('error', errorMessage(e)))}
          className={`min-h-[36px] min-w-[36px] inline-flex items-center justify-center rounded border ${BO} ${FV}`}><Icon name="folder_open" size={18} /></button>
        {m.jobId > 0 && (
          <a href={href('job', m.jobId)} title={t('img.openJob', 'Open the job this result belongs to')}
            className={`min-h-[36px] min-w-[36px] inline-flex items-center justify-center rounded border ${BO} ${FV}`}><Icon name="assignment" size={18} /></a>
        )}
      </div>
    </li>
  );
}

function ScanPanel({ onStarted }: { onStarted: (jobId: number) => void }) {
  const t = useT();
  const caseId = useApp((s) => s.prefs.activeCaseId);
  const toast = useApp((s) => s.toast);
  const [inputs, setInputs] = useState<string[]>([]);
  const [recursive, setRecursive] = useState(true);
  const [byContent, setByContent] = useState(false);
  const [starting, setStarting] = useState(false);
  const add = async (kind: 'files' | 'folder') => {
    const paths = await native<string[]>('dialog.open', { kind, multi: true, title: kind === 'folder' ? t('img.pickFolder', 'Choose folders to scan') : t('img.pickFiles', 'Choose images to scan') });
    setInputs((cur) => [...cur, ...paths.filter((p) => !cur.some((c) => c.toLowerCase() === p.toLowerCase()))]);
  };
  const start = async () => {
    setStarting(true);
    try {
      const job = await call<Job>('job.start', {
        kind: 'image_scan',
        caseId,
        params: { inputs, algorithms: ['sha256'], thumbnails: true, detectByContent: byContent, walk: { recursive } },
      });
      setInputs([]);
      onStarted(job.id);
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setStarting(false);
    }
  };
  return (
    <section aria-label={t('img.scanAria', 'Scan for images')} className={`${SURF} p-lg flex flex-col gap-md`}>
      <h2 className={`font-headline text-headline-md ${T1}`}>{t('img.scanTitle', 'Scan folders for duplicate and similar images')}</h2>
      <p className={`font-body text-label-md ${T2}`}>{t('img.scanText', 'Each image is decoded, its pixels and metadata are hashed, perceptual hashes and a thumbnail are made, and the file gets a SHA-256. Nothing is changed on disk.')}</p>
      <div className="flex flex-wrap gap-sm">
        <Button icon="folder_open" onClick={() => void add('folder')}>{t('img.addFolder', 'Add Folder…')}</Button>
        <Button icon="image" onClick={() => void add('files')}>{t('img.addFiles', 'Add Images…')}</Button>
      </div>
      {inputs.length > 0 && (
        <ul className={`border ${BO} rounded divide-y divide-light-outline dark:divide-dark-outline`}>
          {inputs.map((p) => (
            <li key={p} className="px-md py-xs flex items-center justify-between gap-sm">
              <span className={`font-mono text-mono-sm ${T1} break-all`}>{p}</span>
              <button type="button" onClick={() => setInputs(inputs.filter((x) => x !== p))} className={`min-h-[36px] px-sm rounded font-label text-label-sm text-error ${FV}`}>{t('new.remove', 'Remove')}</button>
            </li>
          ))}
        </ul>
      )}
      <div className="flex flex-wrap gap-md">
        <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}><input type="checkbox" className="text-primary" checked={recursive} onChange={(e) => setRecursive(e.target.checked)} />{t('new.recursive', 'Include sub-folders')}</label>
        <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`} title={t('img.byContentTitle', 'Reads the first bytes of every file, so it is slower on large folders')}>
          <input type="checkbox" className="text-primary" checked={byContent} onChange={(e) => setByContent(e.target.checked)} />{t('img.byContent', 'Also find renamed images (check file contents, not just extensions)')}
        </label>
      </div>
      <div><Button kind="primary" icon="play_arrow" disabled={inputs.length === 0 || starting} onClick={() => void start()}>{t('img.startScan', 'Start Image Scan')}</Button></div>
    </section>
  );
}

function LookupPanel({ algorithm, maxDistance, scope }: { algorithm: SimilarityAlgo; maxDistance: number; scope: object | undefined }) {
  const t = useT();
  const [result, setResult] = useState<SimilarityQuery | null>(null);
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);
  const pick = async () => {
    const [path] = await native<string[]>('dialog.open', { kind: 'files', multi: false, title: t('img.pickQuery', 'Choose an image to look up') });
    if (!path) return;
    setBusy(true);
    setError('');
    try {
      setResult(await call<SimilarityQuery>('similarity.query', { path, algorithm, ...(algorithm === 'pixel' ? {} : { maxDistance }), ...(scope ? { scope } : {}), limit: 200 }));
    } catch (e) {
      setResult(null);
      setError(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };
  return (
    <section aria-label={t('img.lookupAria', 'Look up one image')} className={`${SURF} p-lg flex flex-col gap-md`}>
      <div className="flex flex-wrap items-center justify-between gap-md">
        <div>
          <h2 className={`font-headline text-headline-md ${T1}`}>{t('img.lookupTitle', 'Find images like this one')}</h2>
          <p className={`font-body text-label-md ${T2}`}>{t('img.lookupText', 'Choose any image file; it is compared with the analysed images in the selected scope, using the algorithm and threshold above.')}</p>
        </div>
        <Button icon="image_search" disabled={busy} onClick={() => void pick()}>{busy ? t('img.searching', 'Searching…') : t('img.lookupBtn', 'Choose Image…')}</Button>
      </div>
      {error && <Alert tone="error" icon="error" title={t('img.lookupFailed', 'The lookup failed')}>{error}</Alert>}
      {result && (
        <>
          <div className="flex items-center gap-md">
            <Thumb hex={result.query.image?.thumbnail ?? null} alt={baseName(result.query.path ?? '')} size={96} />
            <div className={`font-body text-label-md ${T2}`}>
              <div className={`font-label text-label-md ${T1} break-all`}>{result.query.path}</div>
              {t('img.lookupSummary', '{found} of {searched} images within {algo} distance {d}', { found: result.found, searched: result.searched, algo: algoLabel(result.algorithm, t), d: result.maxDistance })}
              {result.truncated && ` · ${t('img.truncated', 'only the closest are shown')}`}
            </div>
          </div>
          {result.hits.length === 0
            ? <EmptyState icon="image_search" text={t('img.noHits', 'No analysed image is that close.')} />
            : <ul className="flex flex-wrap gap-sm">{result.hits.map((m) => <Member key={m.itemId} m={m} showDistance={result.algorithm !== 'pixel'} />)}</ul>}
        </>
      )}
    </section>
  );
}

export function ImageAnalysis({ jobId: initialJob }: { jobId?: number }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const ready = useApp((s) => s.engineStatus.state === 'ready');
  const caseId = useApp((s) => s.prefs.activeCaseId);
  const cases = useApp((s) => s.cases);
  const live = useApp((s) => s.live);
  const jobEvents = useApp((s) => s.jobEvents);
  const [scans, setScans] = useState<Job[]>([]);
  const [jobId, setJobId] = useState<number | undefined>(initialJob);
  const [scopeKind, setScopeKind] = useState<ScopeKind>(initialJob ? 'job' : 'all');
  const [algorithm, setAlgorithm] = useState<SimilarityAlgo>('phash');
  const [threshold, setThreshold] = useState<number>(DEFAULT_THRESHOLD.phash);
  const [offset, setOffset] = useState(0);
  const [data, setData] = useState<SimilarityGroups | null>(null);
  const [error, setError] = useState('');

  // Recent image scans, newest first, to choose a scope from.
  useEffect(() => {
    if (!ready) return;
    void call<{ jobs: Job[] }>('job.list', { limit: 200 }).then((r) => {
      const s = r.jobs.filter((j) => j.kind === 'image_scan');
      setScans(s);
      if (jobId === undefined && s[0]) {
        setJobId(s[0].id);
        setScopeKind('job');
      }
    }).catch(() => undefined);
  }, [ready, jobEvents]); // eslint-disable-line react-hooks/exhaustive-deps

  const scanJob = scans.find((j) => j.id === jobId);
  const running = jobId !== undefined ? live[jobId] : undefined;
  const scope = useMemo(() => {
    if (scopeKind === 'job' && jobId !== undefined) return { jobId };
    if (scopeKind === 'case' && caseId != null) return { caseId };
    return undefined;
  }, [scopeKind, jobId, caseId]);

  // Reload groups when the scope, algorithm or threshold changes (debounced for the slider).
  useEffect(() => {
    if (!ready || running) return;
    const h = setTimeout(() => {
      call<SimilarityGroups>('similarity.groups', {
        algorithm, ...(algorithm === 'pixel' ? {} : { maxDistance: threshold }), ...(scope ? { scope } : {}), offset, limit: GROUP_PAGE,
      }).then((g) => { setData(g); setError(''); }).catch((e) => { setData(null); setError(errorMessage(e)); });
    }, 200);
    return () => clearTimeout(h);
  }, [ready, running, algorithm, threshold, scope, offset, jobEvents]);

  const chooseAlgo = (a: SimilarityAlgo) => {
    setAlgorithm(a);
    if (a !== 'pixel') setThreshold(DEFAULT_THRESHOLD[a]);
    setOffset(0);
  };
  const activeCase = cases.find((c) => c.id === caseId);
  const bits = algorithm === 'pixel' ? 0 : BITS[algorithm];

  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.images', 'Image Analysis') }]}
        title={t('img.pageTitle', 'Image Analysis')}
        subtitle={t('img.pageSubtitle', 'Find exact duplicates (identical pixels, even across formats) and visually similar images (resized, recompressed or lightly edited copies).')} />

      <ScanPanel onStarted={(id) => { setJobId(id); setScopeKind('job'); setOffset(0); navigate('images', undefined, { job: String(id) }); }} />

      {running && (
        <section className={`${SURF} p-md flex flex-col gap-sm`} role="status" aria-live="polite">
          <div className="flex flex-wrap justify-between gap-sm">
            <span className={`font-label text-label-md ${T1}`}>
              {running.phase === 'grouping' ? t('phase.grouping', 'Finding duplicate and similar images') : t('img.analysing', 'Analysing images: {d} of {n}', { d: formatNumber(running.filesDone, loc), n: formatNumber(running.filesTotal, loc) })}
            </span>
            <a href={href('job', running.jobId)} className={`font-label text-label-md text-primary underline ${FV}`}>{t('img.openScan', 'Open scan details')}</a>
          </div>
          <ProgressBar value={running.filesTotal > 0 ? running.filesDone / running.filesTotal : 0} label={t('job.progressLabel', 'Progress')} />
          {running.currentFile && <p className={`font-mono text-mono-sm ${T2} break-all`}>{running.currentFile}</p>}
        </section>
      )}

      <section aria-label={t('img.groupsAria', 'Duplicate groups')} className={`${SURF} p-lg flex flex-col gap-md`}>
        <div className="grid grid-cols-1 lg:grid-cols-3 gap-md">
          <div className="flex flex-col gap-xs">
            <label htmlFor="img-scope" className={`font-label text-label-md ${T1}`}>{t('img.scope', 'Images to search')}</label>
            <select id="img-scope" className={`${INPUT} font-label text-label-md`}
              value={scopeKind === 'job' && jobId !== undefined ? `job:${jobId}` : scopeKind}
              onChange={(e) => {
                const v = e.target.value;
                if (v.startsWith('job:')) { setJobId(Number(v.slice(4))); setScopeKind('job'); } else setScopeKind(v as ScopeKind);
                setOffset(0);
              }}>
              {scans.map((j) => (
                <option key={j.id} value={`job:${j.id}`}>{t('img.scopeJob', 'Scan {id} · {when} · {n} files', { id: j.displayId, when: utcString(j.createdUtc, false), n: formatNumber(j.filesTotal, loc) })}</option>
              ))}
              {jobId !== undefined && !scanJob && <option value={`job:${jobId}`}>{t('img.scopeJobId', 'Job #{id}', { id: jobId })}</option>}
              {activeCase && <option value="case">{t('img.scopeCase', 'All images in case {code}', { code: activeCase.code })}</option>}
              <option value="all">{t('img.scopeAll', 'All analysed images')}</option>
            </select>
          </div>
          <div className="flex flex-col gap-xs">
            <label htmlFor="img-algo" className={`font-label text-label-md ${T1}`}>{t('img.algorithm', 'Match by')}</label>
            <select id="img-algo" className={`${INPUT} font-label text-label-md`} value={algorithm} onChange={(e) => chooseAlgo(e.target.value as SimilarityAlgo)}>
              <option value="pixel">{algoLabel('pixel', t)}</option>
              {PERCEPTUAL.map((a) => <option key={a} value={a}>{algoLabel(a, t)}</option>)}
            </select>
          </div>
          <div className="flex flex-col gap-xs">
            <label htmlFor="img-thr" className={`font-label text-label-md ${T1}`}>
              {algorithm === 'pixel' ? t('img.thrExact', 'Threshold: exact match only') : t('img.thr', 'Threshold: {n} of {bits} bits (default {d})', { n: threshold, bits, d: DEFAULT_THRESHOLD[algorithm] })}
            </label>
            <input id="img-thr" type="range" min={0} max={algorithm === 'pdq' ? 96 : 24} disabled={algorithm === 'pixel'} value={algorithm === 'pixel' ? 0 : threshold}
              onChange={(e) => { setThreshold(Number(e.target.value)); setOffset(0); }} className="min-h-[44px]" />
          </div>
        </div>
        <p className={`font-body text-label-sm ${T2} ${algorithm === 'ahash' || algorithm === 'whash' ? 'text-warning' : ''}`}>
          {(algorithm === 'ahash' || algorithm === 'whash') && <Icon name="warning" size={16} />} {algoNote(algorithm, t)}
        </p>

        {error && <Alert tone="error" icon="error" title={t('img.groupsFailed', 'Groups could not be loaded')}>{error}</Alert>}
        {data && (
          <div className={`font-label text-label-md ${T2} tabular-nums`}>
            {t('img.groupStats', '{g} groups · {f} files in groups · {c} of {n} images compared', {
              g: formatNumber(data.totalGroups, loc), f: formatNumber(data.totalFiles, loc), c: formatNumber(data.considered, loc), n: formatNumber(data.images, loc) })}
          </div>
        )}
        {data && data.images === 0 && (
          <EmptyState icon="photo_library" text={t('img.noImages', 'There are no analysed images here yet. Scan a folder above, or hash files with “Perceptual hashes” or “Raw pixel hash” turned on.')} />
        )}
        {data && data.images > 0 && data.groups.length === 0 && (
          <EmptyState icon="check_circle" text={algorithm === 'pixel' ? t('img.noExact', 'No two images have identical pixels.') : t('img.noSimilar', 'No images are within this distance of each other.')} />
        )}
        {data?.groups.map((g) => (
          <div key={g.index} className={`rounded border ${BO} ${SUBTLE} p-md flex flex-col gap-sm`}>
            <div className="flex flex-wrap items-center gap-sm">
              <span className={`font-title text-title-lg ${T1}`}>{t('img.group', 'Group {n}', { n: g.index + 1 })}</span>
              <Badge tone="neutral">{t('img.groupSize', '{n} images', { n: g.size })}</Badge>
              {algorithm !== 'pixel' && <Badge tone={g.maxDistance === 0 ? 'success' : 'info'}>{t('img.groupMax', 'Furthest from first: {d} bits', { d: g.maxDistance })}</Badge>}
              {g.truncated && <span className={`font-label text-label-sm ${T2}`}>{t('img.groupTruncated', 'First 200 shown')}</span>}
            </div>
            <ul className="flex flex-wrap gap-sm">{g.members.map((m) => <Member key={m.itemId} m={m} showDistance={algorithm !== 'pixel'} />)}</ul>
          </div>
        ))}
        {data && <Pager offset={offset} limit={GROUP_PAGE} total={data.totalGroups} onChange={setOffset} />}
      </section>

      <LookupPanel algorithm={algorithm} maxDistance={threshold} scope={scope} />
    </>
  );
}
