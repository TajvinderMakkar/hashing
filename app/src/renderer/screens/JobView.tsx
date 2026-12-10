import { useCallback, useEffect, useRef, useState } from 'react';
import { call, errorMessage, native } from '../api/client';
import type { Item, Job, LiveJob } from '../api/types';
import { QrCode } from '../components/QrCode';
import { PageHeader } from '../components/Shell';
import {
  Alert, BO, Badge, Button, CopyButton, EmptyState, FV, HOVER, HashText, Icon, Modal, Pager, ProgressBar, SUBTLE, SURF,
  StatusBadge, T1, T2, TBODY, TH, THEAD, statusMeta,
} from '../components/ui';
import { locale, useT, type T } from '../i18n';
import { baseName, formatBytes, formatDuration, formatNumber, formatRate, utcAndLocal, utcString } from '../lib/format';
import { jobAlgorithms, jobKindLabel, jobTitle } from '../lib/jobs';
import { href, navigate } from '../router';
import { useApp } from '../store/app';
import { classificationMeta } from './Libraries';
import { ImageComparePanel, ImageDetailPanel, Thumb } from '../components/image';
import { FuzzyPanel } from '../components/fuzzy';
import { VideoComparePanel, VideoDetailPanel, modeLabel } from '../components/video';

const PAGE = 200;

interface KnownMatch {
  libraryId: number;
  libraryName: string;
  classification: 'known_good' | 'known_bad' | 'unknown';
  algorithm: string;
  fileName: string;
}

// Strongest classification first: a known-bad match outweighs a known-good one.
function knownBadge(item: Item): KnownMatch | null {
  const k = item.detail?.known as KnownMatch[] | undefined;
  if (!Array.isArray(k) || k.length === 0) return null;
  return k.find((x) => x.classification === 'known_bad') ?? k.find((x) => x.classification === 'known_good') ?? k[0]!;
}
type ExportFormat = 'csv' | 'json' | 'checksum' | 'dfxml' | 'pdf';

function useAlgoName() {
  const algorithms = useApp((s) => s.algorithms);
  return (k: string) => {
    const a = algorithms.find((x) => x.key === k);
    return a ? `${a.name} (${a.bits}-bit)` : k;
  };
}

function primaryDigest(item: Item, preferred: string[]): [string, string] | null {
  for (const k of preferred) if (item.digests?.[k]) return [k, item.digests[k]!];
  const e = Object.entries(item.digests ?? {})[0];
  return e ?? null;
}

function LivePanel({ job, live }: { job: Job; live: LiveJob | undefined }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const toast = useApp((s) => s.toast);
  const l = live;
  const bytesTotal = l?.bytesTotal ?? job.bytesTotal;
  const bytesDone = l?.bytesDone ?? job.bytesDone;
  const filesTotal = l?.filesTotal ?? job.filesTotal;
  const filesDone = l?.filesDone ?? job.filesDone;
  const frac = bytesTotal > 0 ? bytesDone / bytesTotal : filesTotal > 0 ? filesDone / filesTotal : 0;
  const state = l?.state ?? job.state;
  const act = async (m: 'job.pause' | 'job.resume' | 'job.cancel') => {
    try {
      await call(m, { jobId: job.id });
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const phase = { scanning: t('phase.scanning', 'Finding files…'), hashing: t('phase.hashing', 'Hashing'), comparing: t('phase.comparing', 'Comparing bytes'), finished: t('phase.finished', 'Finishing'), importing: t('phase.importing', 'Importing hashes'), analyzing: job.kind === 'video_scan' ? t('phase.analyzingVideos', 'Decoding and analysing videos') : job.kind === 'compare' ? t('phase.analyzingMedia', 'Decoding and comparing content') : t('phase.analyzing', 'Analysing images'),
    grouping: job.kind === 'video_scan' ? t('phase.groupingVideos', 'Finding videos with the same content') : t('phase.grouping', 'Finding duplicate and similar images'), queued: t('phase.queued', 'Waiting in queue') }[l?.phase ?? 'queued'] ?? l?.phase;
  return (
    <section aria-label={t('job.progressAria', 'Job progress')} className={`${SURF} p-lg flex flex-col gap-md`}>
      <div className="flex flex-wrap items-center justify-between gap-md">
        <div className="flex items-center gap-sm">
          <StatusBadge status={state} />
          <span className={`font-label text-label-md ${T2}`}>{state === 'queued' ? t('phase.queued', 'Waiting in queue') : phase}</span>
        </div>
        <div className="flex flex-wrap gap-sm">
          {state === 'paused' ? (
            <Button icon="play_arrow" kind="primary" onClick={() => void act('job.resume')}>{t('job.resume', 'Resume')}</Button>
          ) : (
            <Button icon="pause" disabled={state !== 'running'} onClick={() => void act('job.pause')}>{t('job.pause', 'Pause')}</Button>
          )}
          <Button icon="stop" kind="danger" onClick={() => void act('job.cancel')}>{t('job.cancel', 'Cancel')}</Button>
        </div>
      </div>
      <ProgressBar value={frac} label={t('job.progressLabel', 'Progress')} />
      <dl className="grid grid-cols-2 md:grid-cols-5 gap-md">
        {[
          [t('job.files', 'Files'), `${formatNumber(filesDone, loc)} / ${formatNumber(filesTotal, loc)}`],
          [t('job.data', 'Data'), `${formatBytes(bytesDone, loc)} / ${formatBytes(bytesTotal, loc)}`],
          [t('job.speed', 'Speed'), formatRate(l?.bytesPerSec)],
          [t('job.eta', 'Time left'), state === 'paused' ? t('state.paused', 'Paused') : formatDuration(l?.etaSeconds)],
          [t('job.device', 'Device'), l?.device || job.device || '—'],
        ].map(([k, v]) => (
          <div key={k}>
            <dt className={`font-label text-label-sm ${T2}`}>{k}</dt>
            <dd className={`font-mono text-mono-sm ${T1} tabular-nums`}>{v}</dd>
          </div>
        ))}
      </dl>
      {l?.currentFile && <p className={`font-mono text-mono-sm ${T2} break-all`}>{l.currentFile}</p>}
      {(l?.mismatches ?? 0) > 0 && <Badge tone="error" icon="cancel">{t('job.liveMismatch', '{n} mismatches so far', { n: l!.mismatches })}</Badge>}
    </section>
  );
}

function mismatchExplanation(it: Item, t: T, algoName: (k: string) => string): string {
  const d = it.detail ?? {};
  if (d.expected && typeof d.expected === 'string')
    return t('job.mmExpected', 'Computed {algo} differs from the expected value you entered.', { algo: algoName(d.algorithm ?? '') });
  if (d.expected && typeof d.expected === 'object') return t('job.mmManifest', 'The computed digest differs from the checksum file (line {line}).', { line: d.line ?? '?' });
  if (d.previous)
    return t('job.mmPrevious', 'Computed {algo} differs from the record of {job} ({when}), although the file size and modified time are unchanged. The content was altered without updating its timestamp.', {
      algo: algoName(d.previous.algorithm), job: d.previous.job, when: utcString(d.previous.finishedUtc),
    });
  if (d.a && d.b) return t('job.mmCompare', 'The two items have different content.');
  return t('job.mmGeneric', 'The computed digest does not match.');
}

function DetailView({ item, job, onAck }: { item: Item; job: Job; onAck: () => void }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const algoName = useAlgoName();
  const d = item.detail ?? {};
  const primary = primaryDigest(item, ['sha256', ...jobAlgorithms(job)]);
  const qrText = primary ? `${job.displayId} ${primary[0].toUpperCase()}:${primary[1]} ${baseName(item.path)}` : job.displayId;
  return (
    <section aria-label={t('job.recordAria', 'Expanded evidence record and QR label')} className={`${SURF} p-lg grid grid-cols-1 lg:grid-cols-4 gap-lg items-start`}>
      <div className="lg:col-span-3 flex flex-col gap-md min-w-0">
        <div className={`flex flex-wrap items-center justify-between gap-sm border-b ${BO} pb-sm`}>
          <h2 className={`font-headline text-title-lg ${T1} break-all`}>{t('job.expanded', 'Expanded Record: {name}', { name: baseName(item.path) })}</h2>
          <span className={`font-mono text-mono-sm ${T2}`}>{t('job.jobId', 'Job ID: {id}', { id: job.displayId })}</span>
        </div>
        <div className={`font-mono text-mono-sm ${T2} break-all`}>{item.path}</div>
        {item.error && <Alert tone="error" icon="error" title={t('job.itemError', 'This item could not be processed')}>{item.error}</Alert>}
        <div className="grid grid-cols-1 md:grid-cols-2 gap-md font-body text-label-md">
          {Object.entries(item.digests ?? {}).map(([k, v]) => (
            <div key={k} className="min-w-0">
              <div className={`${T2} flex items-center justify-between gap-sm`}><span>{algoName(k)}</span><CopyButton text={v} compact /></div>
              <HashText value={v} className="block mt-xs" />
            </div>
          ))}
          <div>
            <div className={T2}>{t('job.size', 'Size')}</div>
            <div className={`font-mono text-mono-sm ${T1} mt-xs tabular-nums`}>{item.size != null ? `${formatBytes(item.size, loc)} (${formatNumber(item.size, loc)} bytes)` : '—'}</div>
          </div>
          <div>
            <div className={T2}>{t('job.timestamps', 'Timestamps (UTC / Local)')}</div>
            <div className={`font-mono text-mono-sm ${T1} mt-xs tabular-nums`}>{t('job.hashedAt', 'Hashed {t}', { t: utcAndLocal(item.finishedUtc) })}</div>
            {item.mtimeUtc && <div className={`font-mono text-mono-sm ${T2} tabular-nums`}>{t('job.modifiedAt', 'File modified {t}', { t: utcAndLocal(item.mtimeUtc) })}</div>}
          </div>
          {item.cached && <div className={`md:col-span-2 font-label text-label-sm ${T2}`}><Icon name="bolt" size={16} /> {t('job.cachedNote', 'Reused from an earlier hash of this exact file (same path, size and modified time).')}</div>}
        </div>

        {typeof d.expected === 'string' && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.expectedVsComputed', 'Expected value')}</div>
            <HashText value={d.expected} />
            <div className={`font-body text-label-sm ${T2}`}>{d.algorithmMatched ? t('job.matchedWith', 'Matched using {a}', { a: algoName(d.algorithm) }) : t('job.triedAlgos', 'Compared using: {list}', { list: (d.candidates ?? []).map(algoName).join(', ') })}</div>
          </div>
        )}
        {d.expected && typeof d.expected === 'object' && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.manifestExpected', 'Value in the checksum file (line {line})', { line: d.line })}</div>
            {Object.entries(d.expected as Record<string, string>).map(([k, v]) => <div key={k}><span className={`font-label text-label-sm ${T2}`}>{algoName(k)}: </span><HashText value={v} /></div>)}
            {d.expectedSize != null && <div className="font-label text-label-sm text-error">{t('job.sizeDiffers', 'The checksum file lists a size of {n} bytes.', { n: formatNumber(d.expectedSize, loc) })}</div>}
          </div>
        )}
        {Array.isArray(d.known) && d.known.length > 0 && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.knownTitle', 'Found in hash libraries')}</div>
            {(d.known as KnownMatch[]).map((k) => {
              const m = classificationMeta(t, k.classification);
              return (
                <div key={k.libraryId} className="flex flex-wrap items-center gap-sm">
                  <Badge tone={m.tone} icon={m.icon}>{m.label}</Badge>
                  <span className={`font-label text-label-md ${T1}`}>{k.libraryName}</span>
                  <span className={`font-label text-label-sm ${T2}`}>{t('job.knownVia', 'matched by {algo}', { algo: algoName(k.algorithm) })}{k.fileName ? ` · ${k.fileName}` : ''}</span>
                </div>
              );
            })}
          </div>
        )}
        {d.previous && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.previous', 'Earlier record: {job}, {when}', { job: d.previous.job, when: utcString(d.previous.finishedUtc) })}</div>
            <div><span className={`font-label text-label-sm ${T2}`}>{algoName(d.previous.algorithm)}: </span><HashText value={d.previous.value} /></div>
          </div>
        )}
        {d.byteDiff && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.byteDiff', 'Byte comparison')}</div>
            <div className={`font-body text-label-md ${T2}`}>
              {t('job.byteDiffSummary', '{n} differing bytes in the first {c} bytes. First difference at offset {o}.', {
                n: formatNumber(d.byteDiff.differingBytes, loc), c: formatNumber(d.byteDiff.compared, loc), o: d.byteDiff.firstDifference != null ? formatNumber(d.byteDiff.firstDifference, loc) : '—' })}
              {d.byteDiff.sizeA !== d.byteDiff.sizeB && ' ' + t('job.sizesDiffer', 'Sizes differ: A is {a} bytes, B is {b} bytes.', { a: formatNumber(d.byteDiff.sizeA, loc), b: formatNumber(d.byteDiff.sizeB, loc) })}
            </div>
            {d.byteDiff.ranges?.length > 0 && (
              <table className="text-left font-mono text-mono-sm"><thead><tr><th className={`pr-md ${T2}`}>{t('job.offset', 'Offset')}</th><th className={`pr-md ${T2}`}>{t('job.offsetHex', 'Offset (hex)')}</th><th className={T2}>{t('job.length', 'Length')}</th></tr></thead>
                <tbody>{d.byteDiff.ranges.slice(0, 50).map((r: { offset: number; length: number }) => (
                  <tr key={r.offset}><td className="pr-md tabular-nums">{formatNumber(r.offset, loc)}</td><td className="pr-md tabular-nums">0x{r.offset.toString(16).toUpperCase()}</td><td className="tabular-nums">{formatNumber(r.length, loc)}</td></tr>))}</tbody></table>
            )}
            {(d.byteDiff.rangesTruncated || d.byteDiff.ranges?.length > 50) && <div className={`font-label text-label-sm ${T2}`}>{t('job.rangesTruncated', 'Only the first ranges are shown.')}</div>}
          </div>
        )}
        {d.fuzzy && <FuzzyPanel f={d.fuzzy} />}
        {d.a !== undefined && d.b !== undefined && !d.byteDiff && item.kind === 'compare_pair' && (
          <div className={`grid grid-cols-1 md:grid-cols-2 gap-md`}>
            {(['a', 'b'] as const).map((side) => (
              <div key={side} className={`p-md rounded ${SUBTLE} border ${BO}`}>
                <div className={`font-label text-label-sm ${T2}`}>{side === 'a' ? t('verify.itemA', 'Item A (Original)') : t('verify.itemB', 'Item B (Suspect Copy)')}</div>
                {d[side] ? <>
                  <div className={`font-mono text-mono-sm ${T1} break-all`}>{d[side].path}</div>
                  {Object.entries(d[side].digests ?? {}).map(([k, v]) => <div key={k}><span className={`font-label text-label-sm ${T2}`}>{algoName(k)}: </span><HashText value={v as string} /></div>)}
                  {d[side].error && <div className="text-error font-label text-label-sm">{d[side].error}</div>}
                </> : <div className={`font-label text-label-md ${T2}`}>{t('verify.absent', 'Not present')}</div>}
              </div>
            ))}
            {d.movedTo && <div className={`md:col-span-2 font-label text-label-md ${T1}`}>{t('job.movedTo', 'Same content found in B at: {p}', { p: d.movedTo })}</div>}
          </div>
        )}
        {d.image && (item.kind === 'compare_pair' ? <ImageComparePanel cmp={d.image} /> : <ImageDetailPanel image={d.image} />)}
        {d.video && (item.kind === 'compare_pair' ? <VideoComparePanel cmp={d.video} /> : <VideoDetailPanel video={d.video} itemId={d.video.error ? undefined : item.id} />)}
        {d.piecewise && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.piecewise', 'Piecewise hashing: {n} blocks of {s}', { n: formatNumber(d.piecewise.blockCount, loc), s: formatBytes(d.piecewise.blockSize, loc) })}</div>
            <div><span className={`font-label text-label-sm ${T2}`}>{t('job.merkle', 'Merkle root (SHA-256, RFC 6962)')}: </span><HashText value={d.piecewise.merkleRoot} /></div>
            {d.piecewise.blocksOmitted && <div className={`font-label text-label-sm ${T2}`}>{t('job.blocksOmitted', 'Per-block hashes are not stored for more than 100,000 blocks; the Merkle root covers every block.')}</div>}
            {d.piecewise.blocks?.length > 0 && (
              <details><summary className={`cursor-pointer font-label text-label-sm text-primary dark:text-dark-on-surface ${FV}`}>{t('job.showBlocks', 'Show block hashes')}</summary>
                <ol className="font-mono text-mono-sm max-h-64 overflow-y-auto">{(d.piecewise.blocks as string[]).slice(0, 2000).map((h, i) => <li key={i} className="tabular-nums">{i}: {h}</li>)}</ol>
              </details>
            )}
          </div>
        )}
        {d.archive && (
          <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
            <div className={`font-label text-label-md ${T1}`}>{t('job.archive', 'Archive entries ({format}): {n}', { format: d.archive.format, n: d.archive.entries.length })}</div>
            {d.archive.error && <div className="font-label text-label-sm text-error">{d.archive.error}</div>}
            <div className="max-h-80 overflow-y-auto">
              <table className="w-full text-left">
                <tbody className={TBODY}>
                  {(d.archive.entries as { path: string; size: number; digests: Record<string, string>; error: string }[]).slice(0, 2000).map((e, i) => (
                    <tr key={i}><td className={`py-xs pr-md font-mono text-mono-sm ${T1} break-all`}>{e.path}</td><td className={`py-xs pr-md font-mono text-mono-sm ${T2} whitespace-nowrap`}>{formatBytes(e.size, loc)}</td>
                      <td className="py-xs">{e.error ? <span className="text-error font-label text-label-sm">{e.error}</span> : Object.values(e.digests).slice(0, 1).map((v) => <HashText key={v} value={v} />)}</td></tr>
                  ))}
                </tbody>
              </table>
            </div>
          </div>
        )}
        {(item.status === 'mismatch' || item.status === 'changed') && (
          item.acknowledgedBy
            ? <Badge tone="neutral" icon="how_to_reg">{t('job.ackBy', 'Acknowledged by {who}, {when}', { who: item.acknowledgedBy, when: utcString(item.acknowledgedUtc) })}</Badge>
            : <div><Button kind="danger" onClick={onAck}>{t('job.ack', 'Acknowledge Mismatch')}</Button></div>
        )}
      </div>
      <div className={`flex flex-col items-center gap-sm p-md rounded ${SUBTLE} border ${BO}`}>
        <QrCode text={qrText} label={t('job.qrAria', 'QR code of the primary hash')} />
        <span className={`font-label text-label-sm ${T1} text-center`}>{t('job.qrLabel', 'Evidence Bag Label QR ({algo})', { algo: primary ? primary[0].toUpperCase() : '—' })}</span>
        <CopyButton text={qrText} label={t('job.copyLabel', 'Copy label text')} />
      </div>
    </section>
  );
}

export function JobView({ id, exportFormat }: { id: number; exportFormat?: string }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const live = useApp((s) => s.live[id]);
  const jobEvents = useApp((s) => s.jobEvents);
  const ready = useApp((s) => s.engineStatus.state === 'ready');
  const cases = useApp((s) => s.cases);
  const toast = useApp((s) => s.toast);
  const algoName = useAlgoName();
  const [job, setJob] = useState<Job | null>(null);
  const [notFound, setNotFound] = useState(false);
  const [items, setItems] = useState<Item[]>([]);
  const [total, setTotal] = useState(0);
  const [offset, setOffset] = useState(0);
  const [filter, setFilter] = useState('');
  const [openItem, setOpenItem] = useState<number | null>(null);
  const [mismatches, setMismatches] = useState<Item[]>([]);
  const [exportOpen, setExportOpen] = useState(false);
  const [busy, setBusy] = useState(false);
  const autoExported = useRef(false);

  const load = useCallback(async () => {
    try {
      const j = await call<Job>('job.get', { jobId: id });
      setJob(j);
      setNotFound(false);
      const page = await call<{ items: Item[]; total: number }>('job.results', { jobId: id, offset, limit: PAGE, ...(filter ? { status: filter } : {}) });
      setItems(page.items);
      setTotal(page.total);
      const mm = await call<{ items: Item[] }>('job.results', { jobId: id, status: 'mismatch', limit: 20 });
      setMismatches(mm.items);
    } catch (e) {
      if ((e as { kind?: string }).kind === 'NotFound') setNotFound(true);
      else toast('error', errorMessage(e));
    }
  }, [id, offset, filter, toast]);

  useEffect(() => {
    if (ready) void load();
  }, [ready, load, jobEvents]);

  // While running, refresh the table every 2 s so finished items appear.
  const running = live && (live.state === 'running' || live.state === 'paused' || live.state === 'queued');
  useEffect(() => {
    if (!running) return;
    const h = setInterval(() => void load(), 2000);
    return () => clearInterval(h);
  }, [running, load]);

  const finished = job && ['completed', 'cancelled', 'failed'].includes(job.state);

  const doExport = useCallback(async (fmt: ExportFormat, algorithm?: string) => {
    if (!job) return;
    setExportOpen(false);
    setBusy(true);
    try {
      const name = `${job.displayId}`;
      const r = fmt === 'pdf'
        ? await native<{ path: string } | null>('report.pdf', { jobId: job.id, suggestedName: `${name} report` })
        : await native<{ path: string; items: number } | null>('export.save', { jobId: job.id, format: fmt, suggestedName: name, ...(algorithm ? { algorithm } : {}) });
      if (r) toast('success', t('job.exported', 'Saved {path}', { path: r.path }));
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setBusy(false);
    }
  }, [job, toast, t]);

  useEffect(() => {
    if (finished && job?.state === 'completed' && exportFormat && !autoExported.current) {
      autoExported.current = true;
      const fmt = exportFormat as ExportFormat;
      if (['csv', 'json', 'checksum', 'dfxml', 'pdf'].includes(fmt)) void doExport(fmt, fmt === 'checksum' ? jobAlgorithms(job).find((a) => !a.startsWith('hmac')) : undefined);
      history.replaceState(null, '', href('job', job.id));
    }
  }, [finished, job, exportFormat, doExport]);

  const ack = async (itemId: number) => {
    try {
      const r = await call<{ ok: boolean; by: string }>('results.acknowledge', { itemId });
      if (r.ok) toast('success', t('job.acked', 'Acknowledged by {who}', { who: r.by }));
      await load();
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };

  const copyAll = async () => {
    if (!job) return;
    const rows: string[] = [];
    for (let o = 0; ; o += 5000) {
      const p = await call<{ items: Item[]; total: number }>('job.results', { jobId: job.id, offset: o, limit: 5000 });
      for (const it of p.items) for (const [k, v] of Object.entries(it.digests ?? {})) rows.push(`${it.path}\t${k}\t${v}\t${it.status}`);
      if (o + p.items.length >= p.total || p.items.length === 0) break;
    }
    await native('clipboard.write', { text: rows.join('\r\n') });
    toast('success', t('job.copiedAll', 'Copied {n} digests to the clipboard', { n: rows.length }));
  };

  const resumeInterrupted = async () => {
    if (!job) return;
    try {
      await call('job.resumeInterrupted', { jobId: job.id });
      await load();
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };

  if (notFound) return <EmptyState icon="search_off" text={t('job.notFound', 'This job no longer exists. It may have been deleted.')} action={<a className={`text-primary underline ${FV}`} href={href('batch')}>{t('nav.batch', 'Batch Jobs')}</a>} />;
  if (!job) return <EmptyState icon="hourglass_top" text={t('common.loading', 'Loading…')} />;

  const counts: Record<string, number> = live?.counts ?? job.summary?.counts ?? {};
  const algos = jobAlgorithms(job);
  const caseLabel = cases.find((c) => c.id === job.caseId);
  const openMismatches = mismatches.filter((m) => !m.acknowledgedBy);
  const subtitle = finished
    ? t('job.subtitleDone', '{state} {when} • {n} items • {kind}', { state: statusMeta(t, job.state).label, when: utcAndLocal(job.finishedUtc), n: formatNumber(job.filesTotal, loc), kind: jobKindLabel(job.kind, t) })
    : t('job.subtitleRunning', 'Started {when} • {kind}', { when: utcAndLocal(job.startedUtc ?? job.createdUtc), kind: jobKindLabel(job.kind, t) });

  return (
    <>
      <PageHeader
        crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.batch', 'Batch Jobs'), href: href('batch') }, { label: t('job.crumb', '{id} Results', { id: job.displayId }) }]}
        title={t('job.title', 'Verification Results — {id}', { id: job.displayId })}
        subtitle={<span className="tabular-nums">{subtitle}{caseLabel ? ` • ${caseLabel.code}` : ''}<br /><span className="break-all">{jobTitle(job, t)}</span></span>}
        actions={finished ? <>
          <Button icon="content_copy" onClick={() => void copyAll()} disabled={total === 0}>{t('job.copyAll', 'Copy All')}</Button>
          <Button icon="download" onClick={() => setExportOpen(true)} disabled={busy || total === 0}>{busy ? t('job.exporting', 'Saving…') : t('job.export', 'Export')}</Button>
          <Button kind="primary" icon="verified_user" onClick={() => navigate('verify', undefined, job.kind === 'file_hash' && job.params.inputs?.length === 1 ? { path: job.params.inputs[0] } : {})}>{t('job.verifyAgainst', 'Verify Against…')}</Button>
        </> : undefined}
      />

      {!finished && job.state !== 'interrupted' && <LivePanel job={job} live={live} />}
      {job.state === 'interrupted' && (
        <Alert tone="warning" icon="warning" title={t('job.interrupted', 'This job was interrupted')}
          action={<Button kind="primary" icon="play_arrow" onClick={() => void resumeInterrupted()}>{t('job.resumeInterrupted', 'Resume (skip finished files)')}</Button>}>
          {t('job.interruptedText', 'HashVault closed or the engine stopped while this job was running. {n} items had finished and are kept.', { n: formatNumber(job.filesDone, loc) })}
        </Alert>
      )}
      {job.state === 'failed' && <Alert tone="error" icon="error" title={t('job.failed', 'The job could not be completed')}>{job.error}</Alert>}
      {(job.summary?.known?.bad ?? 0) > 0 && (
        <Alert tone="error" icon="dangerous" title={job.summary.known.bad === 1 ? t('job.knownBadTitle1', '1 file matches a known-bad hash library') : t('job.knownBadTitle', '{n} files match a known-bad hash library', { n: job.summary.known.bad })}>
          {t('job.knownBadText', 'These files are marked “Known bad” in the results below. Open a file to see which library matched.')}
        </Alert>
      )}
      {job.kind === 'library_import' && job.state === 'completed' && job.summary?.library && (
        <Alert tone="success" icon="library_add_check" title={t('job.libImported', 'Imported {n} hashes into the library “{name}”', { n: formatNumber(job.summary.library.entries, loc), name: job.params?.name ?? '' })}
          action={<Button onClick={() => navigate('libraries')}>{t('nav.libraries', 'Hash Libraries')}</Button>}>
          {t('job.libImportedText', '{r} records read; {s} lines had no recognizable hash.', { r: formatNumber(job.summary.library.records, loc), s: formatNumber(job.summary.library.skippedLines, loc) })}
        </Alert>
      )}

      {job.kind === 'image_scan' && job.state === 'completed' && job.summary?.images && (
        <Alert tone="info" icon="photo_library"
          title={t('job.imgScanTitle', '{n} images analysed: {e} exact duplicate groups, {s} groups of similar images', {
            n: formatNumber(job.summary.images.analysed, loc), e: formatNumber(job.summary.images.exactGroups, loc), s: formatNumber(job.summary.images.similarGroups, loc) })}
          action={<Button kind="primary" icon="photo_library" onClick={() => navigate('images', undefined, { job: String(job.id) })}>{t('job.viewGroups', 'View groups')}</Button>}>
          {t('job.imgScanText', '{ef} files have an exact pixel duplicate; {sf} files are within pHash distance {thr} of another. {ni} files were not images.', {
            ef: formatNumber(job.summary.images.exactFiles, loc), sf: formatNumber(job.summary.images.similarFiles, loc), thr: job.summary.images.similarThreshold,
            ni: formatNumber((job.summary.images.nonImages ?? 0) + (job.summary.images.skippedByExtension ?? 0), loc) })}
        </Alert>
      )}
      {job.kind === 'video_scan' && job.state === 'completed' && job.summary?.videos && (
        <Alert tone="info" icon="video_library"
          title={t('job.vidScanTitle', '{n} videos analysed: {g} groups of videos with the same content', {
            n: formatNumber(job.summary.videos.analysed, loc), g: formatNumber(job.summary.videos.groups, loc) })}
          action={<Button kind="primary" icon="video_library" onClick={() => navigate('videos', undefined, { job: String(job.id) })}>{t('job.viewGroups', 'View groups')}</Button>}>
          {t('job.vidScanText', '{gf} videos share their content with another; {fs} frames hashed ({mode}). {nv} files were not videos.', {
            gf: formatNumber(job.summary.videos.groupedFiles, loc), fs: formatNumber(job.summary.videos.framesSampled, loc), mode: modeLabel(job.summary.videos.mode, t),
            nv: formatNumber((job.summary.videos.nonVideos ?? 0) + (job.summary.videos.skippedByExtension ?? 0), loc) })}
          {(job.summary.videos.decodeErrors ?? 0) > 0 && ` ${t('job.vidDecodeErrors', '{n} decoding errors were found; open a video to see where.', { n: formatNumber(job.summary.videos.decodeErrors, loc) })}`}
        </Alert>
      )}
      {job.kind === 'file_hash' && job.state === 'completed' && (job.summary?.videos?.errors ?? 0) > 0 && (
        <Alert tone="warning" icon="videocam_off" title={t('job.vidErrors', '{n} videos could not be decoded for video analysis', { n: job.summary.videos.errors })}>
          {t('job.vidErrorsText', 'Their file hashes are complete. Open a file to see why its video analysis failed.')}
        </Alert>
      )}
      {job.kind === 'file_hash' && job.state === 'completed' && (job.summary?.images?.errors ?? 0) > 0 && (
        <Alert tone="warning" icon="broken_image" title={t('job.imgErrors', '{n} images could not be decoded for image analysis', { n: job.summary.images.errors })}>
          {t('job.imgErrorsText', 'Their file hashes are complete. Open a file to see why its image analysis failed.')}
        </Alert>
      )}

      {openMismatches.length > 0 && (
        <Alert tone="error" icon="cancel"
          title={openMismatches.length === 1 ? t('job.mmTitle', '✕ Mismatch Detected: {name}', { name: baseName(openMismatches[0]!.path) }) : t('job.mmTitleMany', '✕ {n} Mismatches Detected', { n: openMismatches.length })}
          action={openMismatches.length === 1 ? <Button kind="danger" onClick={() => void ack(openMismatches[0]!.id)}>{t('job.ack', 'Acknowledge Mismatch')}</Button> : <Button kind="danger" onClick={() => setFilter('mismatch')}>{t('job.reviewMismatches', 'Review mismatches')}</Button>}>
          {mismatchExplanation(openMismatches[0]!, t, algoName)}
        </Alert>
      )}

      {Object.keys(counts).length > 0 && (
        <div role="group" aria-label={t('job.filterAria', 'Filter results by status')} className="flex flex-wrap gap-sm">
          <button type="button" onClick={() => { setFilter(''); setOffset(0); }} aria-pressed={filter === ''}
            className={`min-h-[36px] px-sm rounded-sm font-label text-label-sm border ${filter === '' ? 'bg-primary text-on-primary border-primary' : `${BO} ${T1} ${HOVER}`} ${FV}`}>
            {t('job.all', 'All: {n}', { n: formatNumber(Object.values(counts).reduce((a, b) => a + b, 0), loc) })}
          </button>
          {Object.entries(counts).map(([k, v]) => (
            <button key={k} type="button" onClick={() => { setFilter(k); setOffset(0); }} aria-pressed={filter === k}
              className={`min-h-[36px] px-sm rounded-sm font-label text-label-sm border ${filter === k ? 'bg-primary text-on-primary border-primary' : `${BO} ${T1} ${HOVER}`} ${FV}`}>
              {statusMeta(t, k).label}: {formatNumber(v, loc)}
            </button>
          ))}
        </div>
      )}

      <div className={`${SURF} overflow-x-auto`}>
        {items.length === 0 ? (
          <EmptyState icon={finished ? 'inventory_2' : 'hourglass_top'} text={finished ? t('job.noItems', 'No results in this view.') : t('job.waitingItems', 'Results appear here as files finish.')} />
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}>
              <tr>
                <th scope="col" className={TH}>{t('job.colFile', 'File')}</th>
                <th scope="col" className={TH}>{t('job.colAlgo', 'Algorithm & Bits')}</th>
                <th scope="col" className={TH}>{t('job.colHash', 'Hash Value (8-char blocks)')}</th>
                <th scope="col" className={TH}>{t('job.colCopy', 'Copy')}</th>
                <th scope="col" className={`${TH} min-w-[140px]`}>{t('job.colStatus', 'Status')}</th>
              </tr>
            </thead>
            <tbody className={TBODY}>
              {items.map((it) => {
                const p = primaryDigest(it, algos);
                const extra = Object.keys(it.digests ?? {}).length - 1;
                const open = openItem === it.id;
                return (
                  <tr key={it.id} className={`${it.status === 'mismatch' ? 'bg-error-container/20' : ''} ${open ? 'bg-info-container/30' : ''}`}>
                    <td className="px-md py-md max-w-[360px]">
                      <div className="flex items-start gap-sm">
                      {it.detail?.image?.thumbnail && <Thumb hex={it.detail.image.thumbnail} alt={baseName(it.path)} size={64} />}
                      {it.detail?.video?.thumb && <Thumb hex={it.detail.video.thumb} alt={baseName(it.path)} size={64} />}
                      <div className="min-w-0">
                      <button type="button" onClick={() => setOpenItem(open ? null : it.id)} aria-expanded={open}
                        className={`text-left font-label text-label-md ${T1} hover:underline ${FV} break-all`}>
                        <Icon name={open ? 'expand_less' : 'expand_more'} size={18} /> {it.rel || baseName(it.path)}
                      </button>
                      <div className={`font-body text-label-sm ${T2} tabular-nums`}>{formatBytes(it.size, loc)} • {utcString(it.finishedUtc)}{it.cached ? ` • ${t('job.cached', 'cached')}` : ''}</div>
                      {it.error && <div className="font-label text-label-sm text-error break-words">{it.error}</div>}
                      {it.detail?.image?.error && <div className="font-label text-label-sm text-warning break-words">{t('job.imgItemError', 'Image analysis failed: {e}', { e: it.detail.image.error })}</div>}
                      {it.detail?.video?.error && <div className="font-label text-label-sm text-warning break-words">{t('job.vidItemError', 'Video analysis failed: {e}', { e: it.detail.video.error })}</div>}
                      </div>
                      </div>
                    </td>
                    <td className={`px-md py-md font-label text-label-md ${T2}`}>{p ? algoName(p[0]) : '—'}{extra > 0 ? ` ${t('job.more', '+{n} more', { n: extra })}` : ''}</td>
                    <td className={`px-md py-md font-mono text-mono-sm ${T1} tabular-nums`}>{p ? <HashText value={p[1]} /> : '—'}</td>
                    <td className="px-md py-md">{p && <CopyButton text={p[1]} />}</td>
                    <td className="px-md py-md">
                      <StatusBadge status={it.status} />
                      {(() => {
                        const k = knownBadge(it);
                        if (!k) return null;
                        const m = classificationMeta(t, k.classification);
                        return <div className="mt-xs" title={k.libraryName}><Badge tone={m.tone} icon={m.icon}>{m.label}</Badge></div>;
                      })()}
                      {it.acknowledgedBy && <div className={`font-label text-label-sm ${T2} mt-xs`}>{t('job.ackShort', 'Ack: {who}', { who: it.acknowledgedBy })}</div>}
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
      </div>
      <Pager offset={offset} limit={PAGE} total={total} onChange={setOffset} />

      {openItem != null && items.find((i) => i.id === openItem) && (
        <DetailView item={items.find((i) => i.id === openItem)!} job={job} onAck={() => void ack(openItem)} />
      )}

      {exportOpen && (
        <Modal title={t('job.exportTitle', 'Export results')} onClose={() => setExportOpen(false)}>
          <div className="grid grid-cols-1 gap-sm">
            <Button icon="picture_as_pdf" onClick={() => void doExport('pdf')}>{t('job.exportPdf', 'PDF integrity report')}</Button>
            <Button icon="table" onClick={() => void doExport('csv')}>{t('job.exportCsv', 'CSV (spreadsheet)')}</Button>
            <Button icon="data_object" onClick={() => void doExport('json')}>{t('job.exportJson', 'JSON (complete detail)')}</Button>
            <Button icon="code" onClick={() => void doExport('dfxml')}>{t('job.exportDfxml', 'DFXML (Digital Forensics XML)')}</Button>
            {algos.filter((a) => !a.startsWith('hmac')).map((a) => (
              <Button key={a} icon="checklist" onClick={() => void doExport('checksum', a)}>{t('job.exportChecksum', 'Checksum file — {algo} (sha256sum format)', { algo: algoName(a) })}</Button>
            ))}
          </div>
        </Modal>
      )}
    </>
  );
}

// "Results View" in the sidebar: the most recent job.
export function LatestResults() {
  const t = useT();
  const ready = useApp((s) => s.engineStatus.state === 'ready');
  const [state, setState] = useState<'loading' | 'none'>('loading');
  useEffect(() => {
    if (!ready) return;
    void call<{ jobs: Job[] }>('job.list', { limit: 20 }).then((r) => {
      const j = r.jobs.find((x) => x.kind !== 'library_import');
      if (j) location.replace(href('job', j.id));
      else setState('none');
    });
  }, [ready]);
  return state === 'loading'
    ? <EmptyState icon="hourglass_top" text={t('common.loading', 'Loading…')} />
    : <EmptyState icon="inventory_2" text={t('results.none', 'There are no results yet. Hash or verify a file to see results here.')}
        action={<a href={href('new')} className={`inline-flex items-center gap-sm min-h-[44px] px-md rounded bg-primary text-on-primary font-label text-label-md ${FV}`}><Icon name="fingerprint" />{t('dash.cta', 'Hash a File')}</a>} />;
}
