// Video analysis building blocks: the per-video detail panel with its frame table, the
// per-second timeline strip and the two-video comparison panel.
import { useEffect, useMemo, useState } from 'react';
import { call, errorMessage } from '../api/client';
import type { SampleMode, Timeline, TimelineState, VideoCompare, VideoDetail, VideoFrame, VideoFrames } from '../api/types';
import { locale, useT, type T } from '../i18n';
import { formatBytes, formatNumber } from '../lib/format';
import { useApp } from '../store/app';
import { Thumb } from './image';
import { Alert, BO, Badge, CopyButton, HashText, Pager, SUBTLE, T1, T2, TBODY, TH, THEAD } from './ui';

// 83 ms -> "0:00.083", 3_725_400 -> "1:02:05.400"
export function timecode(ms: number): string {
  const neg = ms < 0;
  let v = Math.abs(Math.round(ms));
  const milli = v % 1000;
  v = Math.floor(v / 1000);
  const s = v % 60;
  const m = Math.floor(v / 60) % 60;
  const h = Math.floor(v / 3600);
  const mm = h > 0 ? String(m).padStart(2, '0') : String(m);
  return `${neg ? '−' : ''}${h > 0 ? `${h}:` : ''}${mm}:${String(s).padStart(2, '0')}.${String(milli).padStart(3, '0')}`;
}

// Whole seconds as "m:ss" (timeline labels).
export function clock(sec: number): string {
  const h = Math.floor(sec / 3600);
  const m = Math.floor(sec / 60) % 60;
  const s = sec % 60;
  return h > 0 ? `${h}:${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}` : `${m}:${String(s).padStart(2, '0')}`;
}

export function modeLabel(m: SampleMode | string, t: T): string {
  return (
    {
      scene: t('vid.mode.scene', 'Scene changes'),
      keyframes: t('vid.mode.keyframes', 'Key frames'),
      interval: t('vid.mode.interval', 'Fixed interval'),
      all: t('vid.mode.all', 'Every frame'),
    }[m] ?? m
  );
}

export function modeNote(m: SampleMode, t: T): string {
  return {
    scene: t('vid.modeNote.scene', 'Hashes the first frame of each detected scene (a large change in the picture). Good for review and reports.'),
    keyframes: t('vid.modeNote.keyframes', 'Hashes the key frames the encoder stored (often one every few seconds). Fastest: other frames need not be decoded.'),
    interval: t('vid.modeNote.interval', 'Hashes the first frame at or after every interval (for example every second).'),
    all: t('vid.modeNote.all', 'Hashes every decoded frame. Proves frame-for-frame identity, but the frame list is long.'),
  }[m];
}

function Fact({ label, value }: { label: string; value: string }) {
  return (
    <div className="min-w-0">
      <div className={`font-label text-label-sm ${T2}`}>{label}</div>
      <div className={`font-body text-label-md ${T1} break-words`}>{value}</div>
    </div>
  );
}

function FrameRows({ frames }: { frames: VideoFrame[] }) {
  const t = useT();
  return (
    <>
      {frames.map((f) => (
        <tr key={`${f.index}-${f.ptsMs}`}>
          <td className={`px-md py-xs font-mono text-mono-sm ${T1} tabular-nums`}>{f.index}</td>
          <td className={`px-md py-xs font-mono text-mono-sm ${T1} tabular-nums`}>{timecode(f.ptsMs)}</td>
          <td className="px-md py-xs">
            <span className="inline-flex gap-xs">
              {f.key && <Badge tone="neutral">{t('vid.key', 'Key')}</Badge>}
              {f.scene && <Badge tone="info">{t('vid.scene', 'Scene')}</Badge>}
            </span>
          </td>
          <td className="px-md py-xs"><span className="inline-flex items-center gap-xs"><HashText value={f.sha256} /><CopyButton text={f.sha256} compact /></span></td>
          <td className={`px-md py-xs font-mono text-mono-sm ${T2}`}>{f.phash}</td>
        </tr>
      ))}
    </>
  );
}

const FRAME_PAGE = 50;

// Every sampled frame of a stored analysis, paged through video.frames.
export function FrameTable({ itemId, total, preview }: { itemId?: number; total: number; preview?: VideoFrame[] }) {
  const t = useT();
  const [offset, setOffset] = useState(0);
  const [page, setPage] = useState<VideoFrame[] | null>(itemId === undefined ? (preview ?? []) : null);
  const [error, setError] = useState('');
  useEffect(() => {
    if (itemId === undefined) return;
    let live = true;
    call<VideoFrames>('video.frames', { itemId, offset, limit: FRAME_PAGE })
      .then((r) => { if (live) { setPage(r.frames); setError(''); } })
      .catch((e) => { if (live) setError(errorMessage(e)); });
    return () => { live = false; };
  }, [itemId, offset]);
  if (error) return <Alert tone="error" icon="error" title={t('vid.framesFailed', 'The frame list could not be loaded')}>{error}</Alert>;
  return (
    <div className="flex flex-col gap-xs">
      <div className={`overflow-x-auto border ${BO} rounded`}>
        <table className="w-full text-left" aria-label={t('vid.framesTable', 'Sampled frames')}>
          <thead className={THEAD}>
            <tr>
              <th className={TH}>{t('vid.colFrame', 'Frame')}</th>
              <th className={TH}>{t('vid.colTime', 'Time')}</th>
              <th className={TH}>{t('vid.colType', 'Type')}</th>
              <th className={TH}>{t('vid.colSha', 'Frame hash (SHA-256 of decoded picture)')}</th>
              <th className={TH}>{t('vid.colPhash', 'pHash')}</th>
            </tr>
          </thead>
          <tbody className={TBODY}>{page && <FrameRows frames={page} />}</tbody>
        </table>
      </div>
      {itemId !== undefined
        ? <Pager offset={offset} limit={FRAME_PAGE} total={total} onChange={setOffset} />
        : total > (preview?.length ?? 0) && <span className={`font-body text-label-sm ${T2}`}>{t('vid.firstOnly', 'First {n} of {total} frames shown.', { n: preview?.length ?? 0, total })}</span>}
    </div>
  );
}

export function VideoDetailPanel({ video, itemId }: { video: VideoDetail; itemId?: number }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  if (video.error)
    return (
      <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
        <div className={`font-label text-label-md ${T1}`}>{t('vid.title', 'Video analysis')}</div>
        <div className="font-label text-label-sm text-error">{t('vid.failed', 'The video could not be analysed: {e}', { e: video.error })}</div>
        <div className={`font-body text-label-sm ${T2}`}>{t('img.failedNote', 'The file hashes above are unaffected.')}</div>
      </div>
    );
  const vs = video.streams.find((s) => s.index === video.videoStream);
  const summary = [
    video.containerLong || video.container,
    video.durationMs > 0 ? timecode(video.durationMs) : null,
    vs?.width ? `${vs.width} × ${vs.height}` : null,
    vs?.fps ? t('vid.fps', '{n} fps', { n: vs.fps }) : null,
  ].filter(Boolean).join(' · ');
  return (
    <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-md`}>
      <div className="flex flex-wrap items-start gap-md">
        <Thumb hex={video.thumb} alt={t('vid.thumbAlt', 'Video thumbnail (frame at 10% of the duration)')} size={160} />
        <div className="flex-1 min-w-[240px] flex flex-col gap-xs">
          <div className={`font-label text-label-md ${T1}`}>{t('vid.title', 'Video analysis')}</div>
          <div className={`font-body text-label-md ${T2}`}>{summary}</div>
          {video.decodeErrors !== undefined && video.decodeErrors > 0 && (
            <Badge tone="warning" icon="warning">{t('vid.decodeErrors', '{n} decoding errors', { n: video.decodeErrors })}</Badge>
          )}
          {video.notes.length > 0 && (
            <ul className={`font-body text-label-sm ${T2} list-disc pl-md`}>{video.notes.map((n) => <li key={n}>{n}</li>)}</ul>
          )}
        </div>
      </div>
      {video.decoder && (
        <div className="grid grid-cols-2 md:grid-cols-4 gap-md">
          <Fact label={t('vid.decoder', 'Decoder')} value={video.decoder} />
          <Fact label={t('vid.frameFormat', 'Picture format')} value={video.frameFormat ?? '—'} />
          <Fact label={t('vid.framesDecoded', 'Frames decoded')} value={formatNumber(video.framesDecoded ?? 0, loc)} />
          <Fact label={t('vid.keyframes', 'Key frames')} value={formatNumber(video.keyframes ?? 0, loc)} />
          {video.mode && <Fact label={t('vid.sampling', 'Frame sampling')} value={
            video.mode === 'interval' ? t('vid.everyN', 'Every {n} s', { n: (video.intervalMs ?? 0) / 1000 })
              : video.mode === 'scene' ? t('vid.scenesFound', '{n} scenes (threshold {thr})', { n: video.scenes ?? 0, thr: video.sceneThreshold ?? 0 })
                : modeLabel(video.mode, t)} />}
          {video.fingerprintSeconds !== undefined && (
            <Fact label={t('vid.fingerprint', 'Fingerprint')} value={t('vid.fpValue', '{n} seconds ({u} usable)', { n: video.fingerprintSeconds, u: video.usableSeconds ?? 0 })} />
          )}
        </div>
      )}
      <div className="flex flex-col gap-xs">
        <div className={`font-label text-label-md ${T1}`}>{t('vid.streams', 'Streams')}</div>
        <div className={`overflow-x-auto border ${BO} rounded`}>
          <table className="w-full text-left">
            <thead className={THEAD}>
              <tr>
                <th className={TH}>#</th>
                <th className={TH}>{t('vid.colStream', 'Stream')}</th>
                <th className={TH}>{t('vid.colPackets', 'Packets')}</th>
                <th className={TH}>{t('vid.colStreamSha', 'Stream hash (SHA-256 of packet data)')}</th>
              </tr>
            </thead>
            <tbody className={TBODY}>
              {video.streams.map((s) => (
                <tr key={s.index}>
                  <td className={`px-md py-xs font-mono text-mono-sm ${T1}`}>{s.index}</td>
                  <td className={`px-md py-xs font-body text-label-md ${T1}`}>
                    {s.type} · {s.codecLong || s.codec}{s.profile ? ` (${s.profile})` : ''}
                    <div className={`font-body text-label-sm ${T2}`}>
                      {s.type === 'video' && s.width ? `${s.width} × ${s.height}${s.pixFmt ? ` · ${s.pixFmt}` : ''}${s.coverArt ? ` · ${t('vid.coverArt', 'cover art')}` : ''}` : ''}
                      {s.type === 'audio' && s.sampleRate ? `${formatNumber(s.sampleRate, loc)} Hz · ${t('vid.channels', 'Channels: {n}', { n: s.channels ?? 0 })}` : ''}
                      {s.language ? ` · ${s.language}` : ''}
                    </div>
                  </td>
                  <td className={`px-md py-xs font-mono text-mono-sm ${T1} tabular-nums`}>
                    {s.packets !== undefined ? `${formatNumber(s.packets, loc)} · ${formatBytes(s.bytes ?? 0, loc)}` : '—'}
                  </td>
                  <td className="px-md py-xs">{s.sha256 ? <span className="inline-flex items-center gap-xs"><HashText value={s.sha256} /><CopyButton text={s.sha256} compact /></span> : '—'}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
        <span className={`font-body text-label-sm ${T2}`}>{t('vid.streamNote', 'A stream hash stays the same when a video is copied into another container without re-encoding (for example MP4 to MKV), unless the packets are rewritten (MPEG-TS uses a different H.264 packaging).')}</span>
      </div>
      {(video.framesSampled ?? 0) > 0 && (
        <div className="flex flex-col gap-xs">
          <div className={`font-label text-label-md ${T1}`}>{t('vid.frames', 'Sampled frames ({n})', { n: formatNumber(video.framesSampled ?? 0, loc) })}</div>
          <FrameTable itemId={itemId} total={video.framesSampled ?? 0} preview={video.firstFrames} />
          <span className={`font-body text-label-sm ${T2}`}>{t('vid.frameNote', 'A frame hash covers the decoded picture itself (every plane at its native bit depth), so two files with the same frame hash show exactly the same picture, whatever their container or encoder settings.')}</span>
        </div>
      )}
    </div>
  );
}

// ---- timeline ----

const STATE_CLASS: Record<TimelineState, string> = {
  same: 'bg-success',
  different: 'bg-error',
  missing: 'bg-light-outline dark:bg-dark-outline',
  flat: 'bg-info',
};

export function stateLabel(s: TimelineState, t: T): string {
  return {
    same: t('vid.state.same', 'Same picture'),
    different: t('vid.state.different', 'Different'),
    missing: t('vid.state.missing', 'Only in one video'),
    flat: t('vid.state.flat', 'Blank in both (cannot compare)'),
  }[s];
}

export function verdictBadge(v: Timeline['verdict'], t: T) {
  if (v === 'same_content') return <Badge tone="success" icon="check_circle">{t('vid.verdict.same', 'Same content')}</Badge>;
  if (v === 'overlapping') return <Badge tone="info" icon="join_inner">{t('vid.verdict.overlap', 'Shares part of its content')}</Badge>;
  return <Badge tone="neutral" icon="block">{t('vid.verdict.different', 'Different content')}</Badge>;
}

interface Run { state: TimelineState; from: number; to: number; a: number; b: number }

// Second-by-second comparison: one bar per second (grouped when longer than 600 s), plus the
// list of stretches that are not the same.
export function TimelineStrip({ tl }: { tl: Timeline }) {
  const t = useT();
  const cells = tl.cells;
  const bucket = Math.max(1, Math.ceil(cells.length / 600));
  const bars = useMemo(() => {
    const out: TimelineState[] = [];
    for (let i = 0; i < cells.length; i += bucket) {
      // A bucket shows its worst state: different > missing > flat > same.
      let s: TimelineState = 'same';
      for (const c of cells.slice(i, i + bucket)) {
        if (c[3] === 'different') { s = 'different'; break; }
        if (c[3] === 'missing') s = 'missing';
        else if (c[3] === 'flat' && s === 'same') s = 'flat';
      }
      out.push(s);
    }
    return out;
  }, [cells, bucket]);
  const runs = useMemo(() => {
    const out: Run[] = [];
    cells.forEach((c, i) => {
      const last = out[out.length - 1];
      if (last && last.state === c[3] && last.to === i - 1) last.to = i;
      else out.push({ state: c[3], from: i, to: i, a: c[0], b: c[1] });
    });
    return out.filter((r) => r.state !== 'same');
  }, [cells]);
  const label = t('vid.tlAria', 'Timeline: {s} seconds the same, {d} different, {m} only in one video, {f} blank', { s: tl.same, d: tl.different, m: tl.missing, f: tl.flat });
  const where = (r: Run) => {
    const len = r.to - r.from + 1;
    const span = (start: number) => (start < 0 ? '—' : `${clock(start)}–${clock(start + len)}`);
    return t('vid.runAt', 'A {a} · B {b}', { a: span(r.a), b: span(r.b) });
  };
  return (
    <div className="flex flex-col gap-sm">
      <div role="img" aria-label={label} className={`flex h-8 w-full rounded overflow-hidden border ${BO}`}>
        {bars.map((s, i) => <span key={i} className={`flex-1 ${STATE_CLASS[s]}`} title={`${clock(i * bucket)} · ${stateLabel(s, t)}`} />)}
      </div>
      <div className={`flex justify-between font-mono text-mono-sm ${T2}`}><span>0:00</span><span>{clock(cells.length)}</span></div>
      <ul className="flex flex-wrap gap-md">
        {(['same', 'different', 'missing', 'flat'] as TimelineState[]).map((s) => (
          <li key={s} className={`inline-flex items-center gap-xs font-label text-label-sm ${T1}`}>
            <span className={`inline-block w-3 h-3 rounded-sm ${STATE_CLASS[s]}`} aria-hidden="true" />
            {stateLabel(s, t)}: {tl[s]}
          </li>
        ))}
      </ul>
      {runs.length > 0 && (
        <details>
          <summary className={`cursor-pointer font-label text-label-md ${T1}`}>{t('vid.runs', 'Stretches that are not the same ({n})', { n: runs.length })}</summary>
          <ul className={`mt-xs font-mono text-mono-sm ${T2} flex flex-col gap-xs`}>
            {runs.slice(0, 100).map((r, i) => <li key={i}>{stateLabel(r.state, t)} · {where(r)}</li>)}
          </ul>
        </details>
      )}
    </div>
  );
}

export function TimelineSummary({ tl }: { tl: Timeline }) {
  const t = useT();
  return (
    <div className="flex flex-col gap-sm">
      <div className="flex flex-wrap items-center gap-sm">
        {verdictBadge(tl.verdict, t)}
        {tl.aligned && tl.offsetSec !== undefined && (
          <span className={`font-body text-label-md ${T2}`}>
            {tl.offsetSec === 0 ? t('vid.offsetZero', 'Aligned at the same time') : tl.offsetSec < 0
              ? t('vid.offsetNeg', 'B starts {n} s into A', { n: -tl.offsetSec })
              : t('vid.offsetPos', 'A starts {n} s into B', { n: tl.offsetSec })}
            {' · '}{t('vid.matched', '{m} of {c} compared seconds match (mean distance {d} bits, threshold {thr})', { m: tl.matchedSeconds ?? 0, c: tl.comparedSeconds ?? 0, d: tl.meanDistance ?? 0, thr: tl.maxDistance })}
          </span>
        )}
        {!tl.aligned && <span className={`font-body text-label-md ${T2}`}>{t('vid.notAligned', 'No second of B matches A at any offset.')}</span>}
      </div>
      <TimelineStrip tl={tl} />
    </div>
  );
}

// Two videos compared by a compare job.
export function VideoComparePanel({ cmp }: { cmp: VideoCompare }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  if (cmp.error) return <div className="font-label text-label-sm text-error">{t('vid.cmpFailed', 'The videos could not be compared: {e}', { e: cmp.error })}</div>;
  return (
    <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-md`}>
      <div className={`font-label text-label-md ${T1}`}>{t('vid.cmpTitle', 'Video comparison')}</div>
      <div className="flex flex-wrap gap-lg">
        {(['a', 'b'] as const).map((s) => {
          const v = cmp[s];
          const vs = v.streams?.find((x) => x.index === v.videoStream);
          return (
            <div key={s} className="flex items-center gap-sm">
              <Thumb hex={v.thumb} alt={s === 'a' ? t('verify.itemA', 'Item A (Original)') : t('verify.itemB', 'Item B (Suspect Copy)')} size={96} />
              <div className={`font-body text-label-sm ${T2}`}>
                <div className={`font-label text-label-md ${T1}`}>{s.toUpperCase()}</div>
                {v.error ? <span className="text-error">{v.error}</span> : `${timecode(v.durationMs)}${vs?.width ? ` · ${vs.width} × ${vs.height}` : ''} · ${vs?.codec ?? ''}`}
              </div>
            </div>
          );
        })}
      </div>
      <div className="flex flex-wrap gap-sm items-center">
        {cmp.frames && (cmp.frames.allIdentical
          ? <Badge tone="success" icon="check_circle">{t('vid.allFramesSame', 'Every frame identical ({n})', { n: formatNumber(cmp.frames.identical, loc) })}</Badge>
          : <Badge tone={cmp.frames.identical > 0 ? 'info' : 'neutral'} icon="compare">{t('vid.someFramesSame', '{n} of {a} frames of A also in B', { n: formatNumber(cmp.frames.identical, loc), a: formatNumber(cmp.frames.sampledA, loc) })}</Badge>)}
        {cmp.streams.map((s, i) => (
          <Badge key={i} tone={s.equal ? 'success' : 'neutral'} icon={s.equal ? 'check_circle' : 'block'}>
            {s.equal ? t('vid.streamSame', '{type} stream identical', { type: s.type }) : s.b === null ? t('vid.streamMissing', '{type} stream only in A', { type: s.type }) : t('vid.streamDiff', '{type} stream differs', { type: s.type })}
          </Badge>
        ))}
      </div>
      {cmp.timeline && <TimelineSummary tl={cmp.timeline} />}
    </div>
  );
}
