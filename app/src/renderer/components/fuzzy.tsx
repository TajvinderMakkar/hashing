// TLSH similarity result of a two-file comparison (engine: detail.fuzzy of a compare_pair item).
import type { FuzzyCompare, TlshVerdict } from '../api/types';
import { useT, type T } from '../i18n';
import { BO, Badge, HashText, SUBTLE, T1, T2 } from './ui';

export function tlshVerdictMeta(t: T, v: TlshVerdict): { label: string; tone: 'success' | 'info' | 'warning' | 'neutral' } {
  switch (v) {
    case 'very_similar': return { label: t('fuzzy.very_similar', 'Very similar'), tone: 'success' };
    case 'similar': return { label: t('fuzzy.similar', 'Similar'), tone: 'info' };
    case 'weakly_similar': return { label: t('fuzzy.weakly_similar', 'Weakly similar'), tone: 'warning' };
    default: return { label: t('fuzzy.not_similar', 'Not similar'), tone: 'neutral' };
  }
}

// One line for tables: "Distance 12 · Very similar".
export function fuzzySummary(t: T, f: FuzzyCompare): string {
  if (f.distance == null) return t('fuzzy.noDigest', 'Not available: a file is too small or too uniform for TLSH (it needs at least 50 varied bytes).');
  return t('fuzzy.summary', 'TLSH distance {d} (0 = near identical; under 30 very similar, under 100 related)', { d: f.distance });
}

export function FuzzyPanel({ f }: { f: FuzzyCompare }) {
  const t = useT();
  const meta = f.verdict ? tlshVerdictMeta(t, f.verdict) : null;
  return (
    <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs`} data-testid="fuzzy-panel">
      <div className={`flex flex-wrap items-center gap-sm font-label text-label-md ${T1}`}>
        {t('fuzzy.title', 'Content similarity (TLSH)')}
        {meta && <Badge tone={meta.tone}>{meta.label}</Badge>}
      </div>
      <div className={`font-body text-label-md ${T2}`}>{fuzzySummary(t, f)}</div>
      {f.falsePositivePercent != null && (
        <div className={`font-body text-label-sm ${T2}`}>
          {t('fuzzy.fp', 'In the TLSH authors’ tests, unrelated files scored this low about {p}% of the time.', { p: f.falsePositivePercent })}
        </div>
      )}
      {(['a', 'b'] as const).map((side) => (
        <div key={side}>
          <span className={`font-label text-label-sm ${T2}`}>{side === 'a' ? 'A' : 'B'}: </span>
          {f[side] ? <HashText value={f[side]!} /> : <span className={`font-label text-label-sm ${T2}`}>{t('fuzzy.none', '— (no TLSH digest)')}</span>}
        </div>
      ))}
      <div className={`font-body text-label-sm ${T2}`}>{t('fuzzy.caveat', 'A similarity hash shows likeness, not identity. Only the cryptographic hashes prove two files are the same.')}</div>
    </div>
  );
}
