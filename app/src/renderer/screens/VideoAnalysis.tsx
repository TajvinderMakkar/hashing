// Video Analysis: scan folders for videos, browse groups of videos with the same content,
// find where a picture or clip appears, and compare two videos second by second.
import { useEffect, useMemo, useState, type ReactNode } from 'react';
import { call, errorMessage, native } from '../api/client';
import type { Job, SampleMode, TimelineCompare, VideoGroups, VideoLocate, VideoLocateHit, VideoMember } from '../api/types';
import { PageHeader } from '../components/Shell';
import { Thumb } from '../components/image';
import { Alert, BO, Badge, Button, EmptyState, FV, INPUT, Icon, Pager, ProgressBar, SUBTLE, SURF, T1, T2 } from '../components/ui';
import { TimelineSummary, modeLabel, modeNote, timecode } from '../components/video';
import { locale, useT } from '../i18n';
import { baseName, formatNumber, utcString } from '../lib/format';
import { href, navigate } from '../router';
import { useApp } from '../store/app';

const GROUP_PAGE = 20;
const DEFAULT_DISTANCE = 10;
type ScopeKind = 'job' | 'case' | 'all';

function MemberCard({ m, extra, onCompare }: { m: VideoMember | VideoLocateHit; extra?: ReactNode; onCompare?: () => void }) {
  const t = useT();
  const toast = useApp((s) => s.toast);
  const name = baseName(m.path);
  return (
    <li className={`flex flex-col gap-xs p-sm rounded border ${BO} w-[188px]`}>
      <Thumb hex={m.thumbnail} alt={name} size={160} />
      <span className={`font-label text-label-sm ${T1} break-all`} title={m.path}>{name}</span>
      <span className={`font-body text-label-sm ${T2} tabular-nums`}>
        {timecode(m.durationMs)} · {m.width} × {m.height} · {m.codec}
      </span>
      {extra}
      <div className="flex gap-xs">
        <button type="button" title={t('img.reveal', 'Show in folder')} aria-label={t('img.revealAria', 'Show {name} in folder', { name })}
          onClick={() => void native('shell.showItem', { path: m.path }).catch((e) => toast('error', errorMessage(e)))}
          className={`min-h-[36px] min-w-[36px] inline-flex items-center justify-center rounded border ${BO} ${FV}`}><Icon name="folder_open" size={18} /></button>
        {m.jobId > 0 && (
          <a href={href('job', m.jobId)} title={t('img.openJob', 'Open the job this result belongs to')}
            className={`min-h-[36px] min-w-[36px] inline-flex items-center justify-center rounded border ${BO} ${FV}`}><Icon name="assignment" size={18} /></a>
        )}
        {onCompare && (
          <button type="button" onClick={onCompare} title={t('vid.compareFirst', 'Compare with the first video of the group')}
            aria-label={t('vid.compareFirstAria', 'Compare {name} with the first video', { name })}
            className={`min-h-[36px] min-w-[36px] inline-flex items-center justify-center rounded border ${BO} ${FV}`}><Icon name="compare" size={18} /></button>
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
  const [mode, setMode] = useState<SampleMode>('scene');
  const [interval, setIntervalSec] = useState(1);
  const [hw, setHw] = useState(false);
  const [starting, setStarting] = useState(false);
  const add = async (kind: 'files' | 'folder') => {
    const paths = await native<string[]>('dialog.open', { kind, multi: true, title: kind === 'folder' ? t('img.pickFolder', 'Choose folders to scan') : t('vid.pickFiles', 'Choose videos to scan') });
    setInputs((cur) => [...cur, ...paths.filter((p) => !cur.some((c) => c.toLowerCase() === p.toLowerCase()))]);
  };
  const start = async () => {
    setStarting(true);
    try {
      const job = await call<Job>('job.start', {
        kind: 'video_scan',
        caseId,
        params: {
          inputs, algorithms: ['sha256'], detectByContent: byContent, walk: { recursive },
          video: { mode, ...(mode === 'interval' ? { intervalSec: interval } : {}), hwDecode: hw },
        },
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
    <section aria-label={t('vid.scanAria', 'Scan for videos')} className={`${SURF} p-lg flex flex-col gap-md`}>
      <h2 className={`font-headline text-headline-md ${T1}`}>{t('vid.scanTitle', 'Scan folders for duplicate videos')}</h2>
      <p className={`font-body text-label-md ${T2}`}>{t('vid.scanText', 'Each video is decoded once: its streams and sampled frames are hashed, a fingerprint of one perceptual hash per second is made, and the file gets a SHA-256. Nothing is changed on disk.')}</p>
      <div className="flex flex-wrap gap-sm">
        <Button icon="folder_open" onClick={() => void add('folder')}>{t('img.addFolder', 'Add Folder…')}</Button>
        <Button icon="movie" onClick={() => void add('files')}>{t('vid.addFiles', 'Add Videos…')}</Button>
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
      <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
        <div className="flex flex-col gap-xs">
          <label htmlFor="vid-mode" className={`font-label text-label-md ${T1}`}>{t('vid.modeLabel', 'Frames to hash')}</label>
          <select id="vid-mode" className={`${INPUT} font-label text-label-md`} value={mode} onChange={(e) => setMode(e.target.value as SampleMode)}>
            {(['scene', 'keyframes', 'interval', 'all'] as SampleMode[]).map((m) => <option key={m} value={m}>{modeLabel(m, t)}</option>)}
          </select>
          <span className={`font-body text-label-sm ${T2}`}>{modeNote(mode, t)}</span>
        </div>
        {mode === 'interval' && (
          <div className="flex flex-col gap-xs">
            <label htmlFor="vid-interval" className={`font-label text-label-md ${T1}`}>{t('vid.intervalLabel', 'Interval (seconds)')}</label>
            <input id="vid-interval" type="number" min={0.04} max={3600} step={0.5} value={interval} className={`${INPUT} font-mono`}
              onChange={(e) => setIntervalSec(Math.min(3600, Math.max(0.04, Number(e.target.value) || 1)))} />
          </div>
        )}
      </div>
      <div className="flex flex-wrap gap-md">
        <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}><input type="checkbox" className="text-primary" checked={recursive} onChange={(e) => setRecursive(e.target.checked)} />{t('new.recursive', 'Include sub-folders')}</label>
        <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`} title={t('img.byContentTitle', 'Reads the first bytes of every file, so it is slower on large folders')}>
          <input type="checkbox" className="text-primary" checked={byContent} onChange={(e) => setByContent(e.target.checked)} />{t('vid.byContent', 'Also find renamed videos (check file contents, not just extensions)')}
        </label>
        <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`} title={t('vid.hwTitle', 'Faster on long, high-resolution videos. Software decoding is used when the graphics card cannot decode a format.')}>
          <input type="checkbox" className="text-primary" checked={hw} onChange={(e) => setHw(e.target.checked)} />{t('vid.hw', 'Use the graphics card to decode (D3D11VA)')}
        </label>
      </div>
      <div><Button kind="primary" icon="play_arrow" disabled={inputs.length === 0 || starting} onClick={() => void start()}>{t('vid.startScan', 'Start Video Scan')}</Button></div>
    </section>
  );
}

function LocatePanel({ maxDistance, scope }: { maxDistance: number; scope: object | undefined }) {
  const t = useT();
  const [result, setResult] = useState<VideoLocate | null>(null);
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);
  const pick = async () => {
    const [path] = await native<string[]>('dialog.open', { kind: 'files', multi: false, title: t('vid.pickLocate', 'Choose a picture or a video clip to find') });
    if (!path) return;
    setBusy(true);
    setError('');
    try {
      setResult(await call<VideoLocate>('video.locate', { path, maxDistance, ...(scope ? { scope } : {}), limit: 100 }));
    } catch (e) {
      setResult(null);
      setError(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };
  return (
    <section aria-label={t('vid.locateAria', 'Find a picture or clip in the videos')} className={`${SURF} p-lg flex flex-col gap-md`}>
      <div className="flex flex-wrap items-center justify-between gap-md">
        <div>
          <h2 className={`font-headline text-headline-md ${T1}`}>{t('vid.locateTitle', 'Where does this appear?')}</h2>
          <p className={`font-body text-label-md ${T2}`}>{t('vid.locateText', 'Choose a picture (for example a screenshot) or a short clip. It is compared with the analysed videos in the selected scope, and each match shows the time it appears.')}</p>
        </div>
        <Button icon="search" disabled={busy} onClick={() => void pick()}>{busy ? t('img.searching', 'Searching…') : t('vid.locateBtn', 'Choose Picture or Clip…')}</Button>
      </div>
      {error && <Alert tone="error" icon="error" title={t('img.lookupFailed', 'The lookup failed')}>{error}</Alert>}
      {result && (
        <>
          <div className={`font-body text-label-md ${T2}`}>
            <div className={`font-label text-label-md ${T1} break-all`}>{result.query.path ?? result.query.phash}</div>
            {result.query.kind === 'image'
              ? t('vid.locateImageSummary', 'Picture found in {found} of {searched} videos (pHash distance {d} or less)', { found: result.found, searched: result.searched, d: result.maxDistance })
              : t('vid.locateClipSummary', 'Clip of {s} s found in {found} of {searched} videos', { s: result.query.seconds ?? 0, found: result.found, searched: result.searched })}
          </div>
          {result.hits.length === 0
            ? <EmptyState icon="search_off" text={t('vid.noHits', 'It does not appear in any analysed video.')} />
            : (
              <ul className="flex flex-wrap gap-sm">
                {result.hits.map((h) => (
                  <MemberCard key={h.itemId} m={h} extra={
                    <Badge tone="info" icon="schedule">
                      {t('vid.at', 'At {time}', { time: timecode(h.atMs) })}
                      {h.distance !== undefined ? ` · ${t('img.dist', 'Distance {n}', { n: h.distance })}` : ''}
                      {h.alignment ? ` · ${t('vid.secondsMatch', '{n} s match', { n: h.alignment.matchedSeconds })}` : ''}
                    </Badge>
                  } />
                ))}
              </ul>
            )}
        </>
      )}
    </section>
  );
}

function ComparePanel({ maxDistance, preset, onClear }: { maxDistance: number; preset: { a: VideoMember; b: VideoMember } | null; onClear: () => void }) {
  const t = useT();
  const [a, setA] = useState<string>('');
  const [b, setB] = useState<string>('');
  const [result, setResult] = useState<TimelineCompare | null>(null);
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);
  const run = async (pa: object, pb: object) => {
    setBusy(true);
    setError('');
    try {
      setResult(await call<TimelineCompare>('video.compareTimeline', { a: pa, b: pb, maxDistance }));
    } catch (e) {
      setResult(null);
      setError(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };
  useEffect(() => {
    if (preset) {
      setA(preset.a.path);
      setB(preset.b.path);
      void run({ itemId: preset.a.itemId }, { itemId: preset.b.itemId });
    }
  }, [preset]); // eslint-disable-line react-hooks/exhaustive-deps
  const pick = async (set: (p: string) => void) => {
    const [path] = await native<string[]>('dialog.open', { kind: 'files', multi: false, title: t('vid.pickVideo', 'Choose a video') });
    if (path) { set(path); onClear(); setResult(null); }
  };
  return (
    <section id="vid-compare" aria-label={t('vid.cmpAria', 'Compare two videos')} className={`${SURF} p-lg flex flex-col gap-md`}>
      <div>
        <h2 className={`font-headline text-headline-md ${T1}`}>{t('vid.tlTitle', 'Compare two videos second by second')}</h2>
        <p className={`font-body text-label-md ${T2}`}>{t('vid.tlText', 'Finds the best alignment of B against A and shows, for every second, whether the pictures match. Use it to see what was cut, inserted or changed.')}</p>
      </div>
      <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
        {([['A', a, setA], ['B', b, setB]] as const).map(([k, v, set]) => (
          <div key={k} className={`flex flex-col gap-xs p-sm rounded border ${BO} ${SUBTLE}`}>
            <span className={`font-label text-label-md ${T1}`}>{t('vid.side', 'Video {k}', { k })}</span>
            <span className={`font-mono text-mono-sm ${v ? T1 : T2} break-all`}>{v || t('vid.noneChosen', 'None chosen')}</span>
            <div><Button icon="movie" onClick={() => void pick(set)}>{t('vid.chooseVideo', 'Choose Video…')}</Button></div>
          </div>
        ))}
      </div>
      <div><Button kind="primary" icon="compare" disabled={!a || !b || busy} onClick={() => void run({ path: a }, { path: b })}>{busy ? t('vid.comparing', 'Comparing…') : t('vid.compareBtn', 'Compare')}</Button></div>
      {error && <Alert tone="error" icon="error" title={t('vid.cmpFailedTitle', 'The comparison failed')}>{error}</Alert>}
      {result && <TimelineSummary tl={result} />}
    </section>
  );
}

export function VideoAnalysis({ jobId: initialJob }: { jobId?: number }) {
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
  const [distance, setDistance] = useState(DEFAULT_DISTANCE);
  const [offset, setOffset] = useState(0);
  const [data, setData] = useState<VideoGroups | null>(null);
  const [error, setError] = useState('');
  const [preset, setPreset] = useState<{ a: VideoMember; b: VideoMember } | null>(null);

  useEffect(() => {
    if (!ready) return;
    void call<{ jobs: Job[] }>('job.list', { limit: 200 }).then((r) => {
      const s = r.jobs.filter((j) => j.kind === 'video_scan');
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

  useEffect(() => {
    if (!ready || running) return;
    const h = setTimeout(() => {
      call<VideoGroups>('video.groups', { maxDistance: distance, ...(scope ? { scope } : {}), offset, limit: GROUP_PAGE })
        .then((g) => { setData(g); setError(''); })
        .catch((e) => { setData(null); setError(errorMessage(e)); });
    }, 200);
    return () => clearTimeout(h);
  }, [ready, running, distance, scope, offset, jobEvents]);

  const activeCase = cases.find((c) => c.id === caseId);
  const compare = (a: VideoMember, b: VideoMember) => {
    setPreset({ a, b });
    document.getElementById('vid-compare')?.scrollIntoView({ behavior: 'smooth' });
  };

  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.videos', 'Video Analysis') }]}
        title={t('vid.pageTitle', 'Video Analysis')}
        subtitle={t('vid.pageSubtitle', 'Find copies of the same video (re-encoded, resized, trimmed or in another container), locate a picture or clip inside videos, and compare two videos second by second.')} />

      <ScanPanel onStarted={(id) => { setJobId(id); setScopeKind('job'); setOffset(0); navigate('videos', undefined, { job: String(id) }); }} />

      {running && (
        <section className={`${SURF} p-md flex flex-col gap-sm`} role="status" aria-live="polite">
          <div className="flex flex-wrap justify-between gap-sm">
            <span className={`font-label text-label-md ${T1}`}>
              {running.phase === 'grouping' ? t('phase.groupingVideos', 'Finding videos with the same content') : t('vid.analysing', 'Analysing videos: {d} of {n}', { d: formatNumber(running.filesDone, loc), n: formatNumber(running.filesTotal, loc) })}
            </span>
            <a href={href('job', running.jobId)} className={`font-label text-label-md text-primary underline ${FV}`}>{t('img.openScan', 'Open scan details')}</a>
          </div>
          <ProgressBar value={running.bytesTotal > 0 ? running.bytesDone / running.bytesTotal : 0} label={t('job.progressLabel', 'Progress')} />
          {running.currentFile && <p className={`font-mono text-mono-sm ${T2} break-all`}>{running.currentFile}</p>}
        </section>
      )}

      <section aria-label={t('vid.groupsAria', 'Videos with the same content')} className={`${SURF} p-lg flex flex-col gap-md`}>
        <div className="grid grid-cols-1 lg:grid-cols-2 gap-md">
          <div className="flex flex-col gap-xs">
            <label htmlFor="vid-scope" className={`font-label text-label-md ${T1}`}>{t('vid.scope', 'Videos to search')}</label>
            <select id="vid-scope" className={`${INPUT} font-label text-label-md`}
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
              {activeCase && <option value="case">{t('vid.scopeCase', 'All videos in case {code}', { code: activeCase.code })}</option>}
              <option value="all">{t('vid.scopeAll', 'All analysed videos')}</option>
            </select>
          </div>
          <div className="flex flex-col gap-xs">
            <label htmlFor="vid-thr" className={`font-label text-label-md ${T1}`}>
              {t('vid.thr', 'Picture tolerance: {n} of 64 bits per second (default {d})', { n: distance, d: DEFAULT_DISTANCE })}
            </label>
            <input id="vid-thr" type="range" min={0} max={20} value={distance} onChange={(e) => { setDistance(Number(e.target.value)); setOffset(0); }} className="min-h-[44px]" />
          </div>
        </div>
        <p className={`font-body text-label-sm ${T2}`}>{t('vid.groupRule', 'Two videos are grouped when, at their best alignment, at least half of the shorter one’s seconds look the same (and at least 3 seconds). Blank seconds (black frames, fades) are not counted.')}</p>

        {error && <Alert tone="error" icon="error" title={t('img.groupsFailed', 'Groups could not be loaded')}>{error}</Alert>}
        {data && (
          <div className={`font-label text-label-md ${T2} tabular-nums`}>
            {t('vid.groupStats', 'Groups: {g} · Videos in groups: {f} · {c} of {n} videos have a fingerprint', {
              g: formatNumber(data.totalGroups, loc), f: formatNumber(data.totalFiles, loc), c: formatNumber(data.considered, loc), n: formatNumber(data.videos, loc) })}
          </div>
        )}
        {data && data.videos === 0 && (
          <EmptyState icon="video_library" text={t('vid.noVideos', 'There are no analysed videos here yet. Scan a folder above, or hash files with video analysis turned on.')} />
        )}
        {data && data.videos > 0 && data.groups.length === 0 && (
          <EmptyState icon="check_circle" text={t('vid.noGroups', 'No two videos share their content at this tolerance.')} />
        )}
        {data?.groups.map((g) => (
          <div key={g.index} className={`rounded border ${BO} ${SUBTLE} p-md flex flex-col gap-sm`}>
            <div className="flex flex-wrap items-center gap-sm">
              <span className={`font-title text-title-lg ${T1}`}>{t('img.group', 'Group {n}', { n: g.index + 1 })}</span>
              <Badge tone="neutral">{t('vid.groupSize', '{n} videos', { n: g.size })}</Badge>
              {g.truncated && <span className={`font-label text-label-sm ${T2}`}>{t('img.groupTruncated', 'First 200 shown')}</span>}
            </div>
            <ul className="flex flex-wrap gap-sm">
              {g.members.map((m, i) => (
                <MemberCard key={m.itemId} m={m}
                  onCompare={i > 0 ? () => compare(g.members[0], m) : undefined}
                  extra={i === 0
                    ? <Badge tone="neutral">{t('vid.reference', 'Reference')}</Badge>
                    : m.alignment
                      ? <Badge tone="info" icon="sync_alt">{m.alignment.offsetSec === 0
                        ? t('vid.alignedSame', 'Same start · {n} s match', { n: m.alignment.matchedSeconds })
                        : t('vid.alignedOffset', 'Offset {o} s · {n} s match', { o: m.alignment.offsetSec, n: m.alignment.matchedSeconds })}</Badge>
                      : <Badge tone="neutral">{t('vid.linked', 'Linked through another member')}</Badge>} />
              ))}
            </ul>
          </div>
        ))}
        {data && <Pager offset={offset} limit={GROUP_PAGE} total={data.totalGroups} onChange={setOffset} />}
      </section>

      <LocatePanel maxDistance={distance} scope={scope} />
      <ComparePanel maxDistance={distance} preset={preset} onClear={() => setPreset(null)} />
    </>
  );
}
