// Image analysis building blocks: thumbnails, the per-image detail panel and the perceptual comparison table.
import { useState, type ReactNode } from 'react';
import type { ImageCompare, ImageDetail, PerceptualAlgo } from '../api/types';
import { locale, useT, type T } from '../i18n';
import { formatBytes, formatNumber } from '../lib/format';
import { useApp } from '../store/app';
import { BO, Badge, CopyButton, HashText, Icon, SUBTLE, T1, T2 } from './ui';

export const PERCEPTUAL: PerceptualAlgo[] = ['phash', 'dhash', 'ahash', 'whash', 'pdq'];

// Defaults measured in the engine's robustness test (see docs/IMAGE_HASHING.md).
export const DEFAULT_THRESHOLD: Record<PerceptualAlgo, number> = { ahash: 5, dhash: 8, phash: 10, whash: 9, pdq: 31 };
export const BITS: Record<PerceptualAlgo, number> = { ahash: 64, dhash: 64, phash: 64, whash: 64, pdq: 256 };

export function algoLabel(a: string, t: T): string {
  return (
    {
      pixel: t('img.algo.pixel', 'Identical pixels'),
      phash: t('img.algo.phash', 'pHash (DCT)'),
      dhash: t('img.algo.dhash', 'dHash (gradient)'),
      ahash: t('img.algo.ahash', 'aHash (average)'),
      whash: t('img.algo.whash', 'wHash (wavelet)'),
      pdq: t('img.algo.pdq', 'PDQ (256-bit)'),
    }[a] ?? a
  );
}

export function algoNote(a: string, t: T): string {
  return (
    {
      pixel: t('img.note.pixel', 'Groups files whose decoded pixels are exactly the same, whatever their format or metadata.'),
      phash: t('img.note.phash', 'Recommended. Tolerates resizing, recompression and small edits; rarely matches unrelated images.'),
      dhash: t('img.note.dhash', 'Tolerates resizing and recompression; sensitive to brightness gradients.'),
      ahash: t('img.note.ahash', 'Low precision: unrelated images with similar light and dark areas can match. Use to widen a search, then check by eye.'),
      whash: t('img.note.whash', 'Low precision: unrelated images can match at the default threshold. Use to widen a search, then check by eye.'),
      pdq: t('img.note.pdq', 'Meta’s PDQ. Very selective and robust to recompression, but not to cropping. Low-detail images (quality under 50) are left out.'),
    }[a] ?? ''
  );
}

export function thumbUrl(hex: string | null | undefined): string | null {
  return hex && /^[0-9a-f]{64}$/.test(hex) ? `hv://thumb/${hex}` : null;
}

export function Thumb({ hex, alt, size = 96 }: { hex: string | null | undefined; alt: string; size?: 64 | 96 | 160 }) {
  const [failed, setFailed] = useState(false);
  const url = thumbUrl(hex);
  const box = { 64: 'w-16 h-16', 96: 'w-24 h-24', 160: 'w-40 h-40' }[size];
  if (!url || failed)
    return (
      <span className={`${box} shrink-0 inline-flex items-center justify-center rounded border ${BO} ${SUBTLE} ${T2}`} role="img" aria-label={alt}>
        <Icon name="image_not_supported" size={24} />
      </span>
    );
  return <img src={url} alt={alt} loading="lazy" onError={() => setFailed(true)} className={`${box} shrink-0 object-contain rounded border ${BO} ${SUBTLE}`} />;
}

function Row({ label, children }: { label: string; children: ReactNode }) {
  return (
    <div className="min-w-0">
      <div className={`font-label text-label-sm ${T2}`}>{label}</div>
      <div className={`font-mono text-mono-sm ${T1} break-all`}>{children}</div>
    </div>
  );
}

export function ImageDetailPanel({ image }: { image: ImageDetail }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  if (image.error)
    return (
      <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`}>
        <div className={`font-label text-label-md ${T1}`}>{t('img.title', 'Image analysis')}</div>
        <div className="font-label text-label-sm text-error">{t('img.failed', 'The image could not be decoded: {e}', { e: image.error })}</div>
        <div className={`font-body text-label-sm ${T2}`}>{t('img.failedNote', 'The file hashes above are unaffected.')}</div>
      </div>
    );
  const exif = image.exif;
  return (
    <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-md`}>
      <div className="flex flex-wrap items-start gap-md">
        <Thumb hex={image.thumbnail} alt={t('img.thumbAlt', 'Thumbnail')} size={160} />
        <div className="flex-1 min-w-[240px] flex flex-col gap-xs">
          <div className={`font-label text-label-md ${T1}`}>{t('img.title', 'Image analysis')}</div>
          <div className={`font-body text-label-md ${T2}`}>
            {t('img.summary', '{format} · {w} × {h} px · {bits}-bit · {ch} channels', {
              format: image.format.toUpperCase(), w: formatNumber(image.width, loc), h: formatNumber(image.height, loc), bits: image.bitDepth, ch: image.channels,
            })}
            {image.frames > 1 && ` · ${t('img.frames', '{n} frames (first frame analysed)', { n: image.frames })}`}
            {image.orientation > 1 && ` · ${t('img.orientation', 'EXIF orientation {n} applied', { n: image.orientation })}`}
          </div>
          {image.notes.length > 0 && (
            <ul className={`font-body text-label-sm ${T2} list-disc pl-md`}>{image.notes.map((n) => <li key={n}>{n}</li>)}</ul>
          )}
        </div>
      </div>
      <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
        {image.pixelSha256 && (
          <div className="min-w-0">
            <div className={`font-label text-label-sm ${T2} flex items-center justify-between gap-sm`}>
              <span>{t('img.pixelHash', 'Raw pixel hash (SHA-256 of decoded pixels)')}</span><CopyButton text={image.pixelSha256} compact />
            </div>
            <HashText value={image.pixelSha256} />
          </div>
        )}
        {image.metadataSha256 !== undefined && (
          <div className="min-w-0">
            <div className={`font-label text-label-sm ${T2} flex items-center justify-between gap-sm`}>
              <span>{t('img.metaHash', 'Metadata hash (SHA-256 of EXIF/XMP/ICC blocks)')}</span>
              {image.metadataSha256 && <CopyButton text={image.metadataSha256} compact />}
            </div>
            {image.metadataSha256 ? <HashText value={image.metadataSha256} /> : <span className={`font-label text-label-sm ${T2}`}>{t('img.noMeta', 'No embedded metadata')}</span>}
          </div>
        )}
      </div>
      {image.metadata && image.metadata.length > 0 && (
        <div className="flex flex-wrap gap-xs">
          {image.metadata.map((m, i) => <Badge key={i} tone="neutral">{m.kind} · {formatBytes(m.size, loc)}</Badge>)}
        </div>
      )}
      {exif && (exif.make || exif.model || exif.software || exif.dateTimeOriginal || exif.dateTime) && (
        <div className="grid grid-cols-2 md:grid-cols-4 gap-md">
          {exif.make && <Row label={t('img.make', 'Camera make')}>{exif.make}</Row>}
          {exif.model && <Row label={t('img.model', 'Camera model')}>{exif.model}</Row>}
          {exif.software && <Row label={t('img.software', 'Software')}>{exif.software}</Row>}
          {(exif.dateTimeOriginal || exif.dateTime) && <Row label={t('img.taken', 'Date taken (camera clock)')}>{exif.dateTimeOriginal || exif.dateTime}</Row>}
        </div>
      )}
      {image.perceptual && (
        <div className="flex flex-col gap-xs">
          <div className={`font-label text-label-md ${T1}`}>{t('img.perceptual', 'Perceptual hashes')}</div>
          <table className="text-left">
            <tbody>
              {PERCEPTUAL.map((a) => (
                <tr key={a}>
                  <td className={`pr-md py-xs font-label text-label-sm ${T2} whitespace-nowrap`}>{algoLabel(a, t)}</td>
                  <td className="py-xs"><HashText value={image.perceptual![a]} /></td>
                  <td className="py-xs pl-sm"><CopyButton text={image.perceptual![a]} compact /></td>
                </tr>
              ))}
            </tbody>
          </table>
          <div className={`font-body text-label-sm ${T2}`}>{t('img.pdqQuality', 'PDQ quality: {q} of 100 (below 50 means too little detail for reliable matching).', { q: image.perceptual.pdqQuality })}</div>
        </div>
      )}
    </div>
  );
}

function Verdict({ ok, yes, no }: { ok: boolean | null; yes: string; no: string }) {
  if (ok == null) return <span>—</span>;
  return ok ? <Badge tone="success" icon="check_circle">{yes}</Badge> : <Badge tone="warning" icon="warning">{no}</Badge>;
}

// Side-by-side image comparison for a two-file compare job.
export function ImageComparePanel({ cmp }: { cmp: ImageCompare }) {
  const t = useT();
  const [algo, setAlgo] = useState<PerceptualAlgo>('phash');
  const [thr, setThr] = useState<number>(cmp.thresholds?.phash ?? DEFAULT_THRESHOLD.phash);
  if (cmp.error) return <div className="font-label text-label-sm text-error">{t('img.cmpFailed', 'The images could not be compared: {e}', { e: cmp.error })}</div>;
  const choose = (a: PerceptualAlgo) => {
    setAlgo(a);
    setThr(cmp.thresholds?.[a] ?? DEFAULT_THRESHOLD[a]);
  };
  const bits = cmp.bits?.[algo] ?? BITS[algo];
  return (
    <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-md`}>
      <div className={`font-label text-label-md ${T1}`}>{t('img.cmpTitle', 'Image comparison')}</div>
      <div className="flex flex-wrap gap-lg">
        {(['a', 'b'] as const).map((s) => (
          <div key={s} className="flex items-center gap-sm">
            <Thumb hex={cmp[s].thumbnail} alt={s === 'a' ? t('verify.itemA', 'Item A (Original)') : t('verify.itemB', 'Item B (Suspect Copy)')} size={96} />
            <div className={`font-body text-label-sm ${T2}`}>
              <div className={`font-label text-label-md ${T1}`}>{s.toUpperCase()}</div>
              {cmp[s].error ? <span className="text-error">{cmp[s].error}</span> : `${cmp[s].format.toUpperCase()} · ${cmp[s].width} × ${cmp[s].height}`}
            </div>
          </div>
        ))}
      </div>
      <div className="flex flex-wrap gap-sm items-center">
        <Verdict ok={cmp.pixelEqual} yes={t('img.pixelSame', 'Same pixels')} no={t('img.pixelDiff', 'Pixels differ')} />
        <Verdict ok={cmp.metadataEqual} yes={t('img.metaSame', 'Same metadata')} no={t('img.metaDiff', 'Metadata differs')} />
        <Verdict ok={cmp.sameDimensions} yes={t('img.dimSame', 'Same dimensions')} no={t('img.dimDiff', 'Different dimensions')} />
      </div>
      {cmp.distances && (
        <>
          <table className="text-left w-full max-w-2xl">
            <thead>
              <tr>
                <th className={`pr-md font-label text-label-sm ${T2}`}>{t('img.colAlgo', 'Algorithm')}</th>
                <th className={`pr-md font-label text-label-sm ${T2}`}>{t('img.colDistance', 'Distance (bits)')}</th>
                <th className={`pr-md font-label text-label-sm ${T2}`}>{t('img.colSimilarity', 'Similarity')}</th>
                <th className={`font-label text-label-sm ${T2}`}>{t('img.colVerdict', 'At threshold')}</th>
              </tr>
            </thead>
            <tbody>
              {PERCEPTUAL.map((a) => {
                const d = cmp.distances![a];
                const b = cmp.bits?.[a] ?? BITS[a];
                const limit = a === algo ? thr : (cmp.thresholds?.[a] ?? DEFAULT_THRESHOLD[a]);
                const similar = d <= limit;
                return (
                  <tr key={a} className={a === algo ? 'bg-info-container/30' : ''}>
                    <td className="pr-md py-xs">
                      <button type="button" onClick={() => choose(a)} aria-pressed={a === algo} className={`font-label text-label-md ${T1} hover:underline`}>{algoLabel(a, t)}</button>
                    </td>
                    <td className={`pr-md py-xs font-mono text-mono-sm ${T1} tabular-nums`}>{d} / {b}</td>
                    <td className={`pr-md py-xs font-mono text-mono-sm ${T1} tabular-nums`}>{(100 * (1 - d / b)).toFixed(1)}%</td>
                    <td className="py-xs">{similar
                      ? <Badge tone="success" icon="check_circle">{t('img.similar', 'Similar (≤ {n})', { n: limit })}</Badge>
                      : <Badge tone="neutral" icon="block">{t('img.notSimilar', 'Not similar (> {n})', { n: limit })}</Badge>}</td>
                  </tr>
                );
              })}
            </tbody>
          </table>
          <div className="flex flex-col gap-xs max-w-2xl">
            <label htmlFor="cmp-thr" className={`font-label text-label-md ${T1}`}>{t('img.thrFor', 'Threshold for {algo}: {n} of {bits} bits', { algo: algoLabel(algo, t), n: thr, bits })}</label>
            <input id="cmp-thr" type="range" min={0} max={algo === 'pdq' ? 128 : 32} value={thr} onChange={(e) => setThr(Number(e.target.value))} />
            <span className={`font-body text-label-sm ${T2}`}>{algoNote(algo, t)}</span>
          </div>
        </>
      )}
    </div>
  );
}
