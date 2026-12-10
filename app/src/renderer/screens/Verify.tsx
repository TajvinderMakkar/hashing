import { useEffect, useState, type DragEvent } from 'react';
import { call, errorMessage, native, pathForFile } from '../api/client';
import type { Item, Job, ManifestInfo, Probe } from '../api/types';
import { PageHeader } from '../components/Shell';
import { ImageComparePanel } from '../components/image';
import { fuzzySummary, tlshVerdictMeta } from '../components/fuzzy';
import { VideoComparePanel } from '../components/video';
import {
  Alert, BO, Badge, Button, FV, HashText, INPUT, Icon, ProgressBar, SUBTLE, SURF, StatusBadge, T1, T2, TBODY, TH, THEAD, statusMeta,
} from '../components/ui';
import { locale, useT } from '../i18n';
import { baseName, formatBytes, formatNumber, formatRate, normalizeHexInput } from '../lib/format';
import { href } from '../router';
import { useApp } from '../store/app';

// Starts a job and follows it to completion.
function useJobRun() {
  const live = useApp((s) => s.live);
  const jobEvents = useApp((s) => s.jobEvents);
  const toast = useApp((s) => s.toast);
  const activeCase = useApp((s) => s.prefs.activeCaseId);
  const [jobId, setJobId] = useState<number | null>(null);
  const [job, setJob] = useState<Job | null>(null);
  const [items, setItems] = useState<Item[]>([]);
  const [total, setTotal] = useState(0);
  useEffect(() => {
    if (jobId == null) return;
    let cancelled = false;
    void call<Job>('job.get', { jobId }).then(async (j) => {
      if (cancelled) return;
      setJob(j);
      if (['completed', 'cancelled', 'failed'].includes(j.state)) {
        const r = await call<{ items: Item[]; total: number }>('job.results', { jobId, limit: 500 });
        if (!cancelled) {
          setItems(r.items);
          setTotal(r.total);
        }
      }
    });
    return () => {
      cancelled = true;
    };
  }, [jobId, jobEvents]);
  const start = async (kind: string, params: object) => {
    setJob(null);
    setItems([]);
    try {
      const j = await call<Job>('job.start', { kind, params, caseId: activeCase });
      setJobId(j.id);
      setJob(j);
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const done = !!job && ['completed', 'cancelled', 'failed'].includes(job.state);
  return { start, job, items, total, done, running: !!job && !done, live: jobId != null ? live[jobId] : undefined, reset: () => { setJobId(null); setJob(null); setItems([]); } };
}

function RunProgress({ run }: { run: ReturnType<typeof useJobRun> }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  if (!run.running) return null;
  const l = run.live;
  const frac = l && l.bytesTotal > 0 ? l.bytesDone / l.bytesTotal : 0;
  return (
    <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-sm`} role="status" aria-live="polite">
      <div className="flex flex-wrap items-center justify-between gap-sm">
        <span className={`font-label text-label-md ${T1}`}>{t('verify.working', 'Hashing… {done} of {total}', { done: formatBytes(l?.bytesDone ?? 0, loc), total: formatBytes(l?.bytesTotal ?? 0, loc) })}</span>
        <span className={`font-mono text-mono-sm ${T2}`}>{formatRate(l?.bytesPerSec)}</span>
        <Button icon="stop" kind="danger" onClick={() => run.job && void call('job.cancel', { jobId: run.job.id })}>{t('job.cancel', 'Cancel')}</Button>
      </div>
      <ProgressBar value={frac} label={t('job.progressLabel', 'Progress')} />
    </div>
  );
}

function PathPicker({ label, value, onChange, kinds, probe }: { label: string; value: string; onChange: (p: string) => void; kinds: ('files' | 'folder')[]; probe?: Probe | null }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const pick = async (kind: 'files' | 'folder') => {
    const r = await native<string[]>('dialog.open', { kind, multi: false });
    if (r[0]) onChange(r[0]);
  };
  const onDrop = (e: DragEvent) => {
    e.preventDefault();
    const f = e.dataTransfer.files[0];
    if (f) onChange(pathForFile(f));
  };
  return (
    <div className="flex flex-col gap-xs" onDragOver={(e) => e.preventDefault()} onDrop={onDrop}>
      <span className={`font-label text-label-md ${T1}`}>{label}</span>
      <div className={`min-h-[44px] px-md py-sm rounded ${SUBTLE} border ${BO} flex items-center justify-between gap-sm`}>
        {value ? (
          <div className="min-w-0">
            <div className={`font-label text-label-md ${T1} break-all`}>{baseName(value)}{probe?.exists && !probe.isDir ? ` (${formatBytes(probe.size, loc)})` : ''}{probe?.isDir ? ` (${t('new.files', '{n} files', { n: formatNumber(probe.entries, loc) })})` : ''}</div>
            <div className={`font-body text-label-sm ${T2} break-all`}>{value}</div>
            {probe && !probe.exists && <div className="font-label text-label-sm text-error">{probe.error}</div>}
          </div>
        ) : (
          <span className={`font-body text-label-md ${T2}`}>{t('verify.dropOrChoose', 'Drop here or choose')}</span>
        )}
        <div className="flex gap-xs shrink-0">
          {kinds.includes('files') && <button type="button" onClick={() => void pick('files')} className={`font-label text-label-sm text-primary dark:text-dark-on-surface hover:underline min-h-[36px] px-xs ${FV}`}>{value ? t('verify.change', 'Change') : t('verify.chooseFile', 'Choose file')}</button>}
          {kinds.includes('folder') && <button type="button" onClick={() => void pick('folder')} className={`font-label text-label-sm text-primary dark:text-dark-on-surface hover:underline min-h-[36px] px-xs ${FV}`}>{t('verify.chooseFolder', 'Choose folder')}</button>}
        </div>
      </div>
    </div>
  );
}

function useProbe(path: string): Probe | null {
  const [p, setP] = useState<Probe | null>(null);
  useEffect(() => {
    if (!path) return setP(null);
    let c = false;
    void call<Probe[]>('fs.probe', { paths: [path] }).then((r) => !c && setP(r[0] ?? null)).catch(() => undefined);
    return () => {
      c = true;
    };
  }, [path]);
  return p;
}

function ExpectedTab({ initialPath }: { initialPath: string }) {
  const t = useT();
  const algorithms = useApp((s) => s.algorithms);
  const [path, setPath] = useState(initialPath);
  const [expected, setExpected] = useState('');
  const [algo, setAlgo] = useState('');
  const probe = useProbe(path);
  const run = useJobRun();
  const hex = normalizeHexInput(expected);
  const validHex = /^[0-9a-f]*$/.test(hex);
  const candidates = algorithms.filter((a) => !a.keyed && a.bits / 4 === hex.length);
  useEffect(() => setAlgo(''), [hex.length]);
  const chosen = algo ? candidates.find((a) => a.key === algo) : candidates.length === 1 ? candidates[0] : undefined;
  const item = run.items[0];
  const algoName = (k?: string) => algorithms.find((a) => a.key === k)?.name ?? k ?? '';
  const canRun = !!path && probe?.exists && !probe.isDir && hex.length > 0 && validHex && candidates.length > 0 && !run.running;
  return (
    <div className={`${SURF} p-lg flex flex-col gap-md`}>
      <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
        <PathPicker label={t('verify.target', 'Target File')} value={path} onChange={(p) => { setPath(p); run.reset(); }} kinds={['files']} probe={probe} />
        <div className="flex flex-col gap-xs">
          <label htmlFor="expected-hash-input" className={`font-label text-label-md ${T1}`}>
            {chosen ? t('verify.expectedNamed', 'Expected {algo} Hash', { algo: chosen.name }) : t('verify.expected', 'Expected Hash')}
          </label>
          <input id="expected-hash-input" type="text" spellCheck={false} autoComplete="off" value={expected} onChange={(e) => { setExpected(e.target.value); run.reset(); }}
            placeholder={t('verify.expectedPlaceholder', 'Paste the hash (spaces, dashes and capitals are ignored)')} className={`${INPUT} font-mono text-mono-sm`} />
          {hex.length > 0 && (!validHex
            ? <span className="font-label text-label-sm text-error">{t('verify.notHex', 'A hash contains only the digits 0–9 and letters a–f.')}</span>
            : candidates.length === 0
              ? <span className="font-label text-label-sm text-error">{t('verify.badLength', '{n} hex characters does not match any supported algorithm (CRC32 = 8, MD5 = 32, SHA-1 = 40, SHA-256 = 64, SHA-512 = 128).', { n: hex.length })}</span>
              : candidates.length > 1 && (
                <div className="flex items-center gap-sm">
                  <label htmlFor="algo-pick" className={`font-label text-label-sm ${T2}`}>{t('verify.algorithm', 'Algorithm:')}</label>
                  <select id="algo-pick" value={algo} onChange={(e) => setAlgo(e.target.value)} className={`${INPUT} min-h-[36px] px-sm font-label text-label-md`}>
                    <option value="">{t('verify.tryAll', 'Try all {n} that fit ({list})', { n: candidates.length, list: candidates.map((c) => c.name).join(', ') })}</option>
                    {candidates.map((c) => <option key={c.key} value={c.key}>{c.name}</option>)}
                  </select>
                </div>
              ))}
        </div>
      </div>
      <div><Button kind="primary" icon="verified" disabled={!canRun} onClick={() => void run.start('verify_expected', { path, expected: hex, ...(algo ? { algorithm: algo } : {}) })}>{t('verify.run', 'Verify File')}</Button></div>
      <RunProgress run={run} />
      {run.done && item && (item.status === 'match' ? (
        <div role="status" aria-live="polite" className="p-lg rounded bg-success-container text-on-success-container border border-success flex flex-wrap items-center justify-between gap-md">
          <div className="flex items-center gap-md">
            <Icon name="check_circle" size={36} />
            <div>
              <div className="font-headline text-headline-md">{t('verify.match', '✓ MATCH — File is identical')}</div>
              <div className="font-body text-body-md">{t('verify.matchText', '{algo} ({bits}-bit) matches the expected digest byte-for-byte.', { algo: algoName(item.detail?.algorithm), bits: algorithms.find((a) => a.key === item.detail?.algorithm)?.bits ?? '' })}</div>
            </div>
          </div>
          <a href={href('job', item.jobId)} className={`font-label text-label-md underline ${FV}`}>{t('verify.openRecord', 'Open full record')}</a>
        </div>
      ) : item.status === 'mismatch' ? (
        <div role="alert" className="p-lg rounded bg-error-container text-on-error-container border border-error flex flex-col gap-md">
          <div className="flex items-center gap-md">
            <Icon name="cancel" size={36} />
            <div>
              <div className="font-headline text-headline-md">{t('verify.mismatch', '✕ MISMATCH — File differs from the expected hash')}</div>
              <div className="font-body text-body-md">{t('verify.mismatchText', 'Either the file was changed, or the expected value belongs to a different file or algorithm.')}</div>
            </div>
          </div>
          <div className="grid grid-cols-1 gap-xs font-label text-label-md">
            <div>{t('verify.expectedLabel', 'Expected:')} <HashText value={hex} className="!text-on-error-container" /></div>
            {Object.entries(item.digests).map(([k, v]) => <div key={k}>{t('verify.computedLabel', 'Computed ({algo}):', { algo: algoName(k) })} <HashText value={v} className="!text-on-error-container" /></div>)}
          </div>
          <a href={href('job', item.jobId)} className={`font-label text-label-md underline ${FV}`}>{t('verify.openRecord', 'Open full record')}</a>
        </div>
      ) : (
        <Alert tone="error" icon="error" title={t('verify.couldNot', 'The file could not be verified')}>{item.error}</Alert>
      ))}
      {run.done && run.job?.state === 'cancelled' && <Alert tone="info" icon="block" title={t('verify.cancelled', 'Verification cancelled')} />}
    </div>
  );
}

function CompareTab() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const [a, setA] = useState('');
  const [b, setB] = useState('');
  const pa = useProbe(a);
  const pb = useProbe(b);
  const run = useJobRun();
  const sameKind = pa && pb && pa.exists && pb.exists && !!pa.isDir === !!pb.isDir;
  const item = run.items[0];
  const isFolder = run.job?.params && pa?.isDir;
  const counts: Record<string, number> = run.job?.summary?.counts ?? {};
  return (
    <div className={`${SURF} p-lg flex flex-col gap-md`}>
      <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
        <PathPicker label={t('verify.itemA', 'Item A (Original)')} value={a} onChange={(p) => { setA(p); run.reset(); }} kinds={['files', 'folder']} probe={pa} />
        <PathPicker label={t('verify.itemB', 'Item B (Suspect Copy)')} value={b} onChange={(p) => { setB(p); run.reset(); }} kinds={['files', 'folder']} probe={pb} />
      </div>
      {pa?.exists && pb?.exists && !sameKind && <span className="font-label text-label-md text-error">{t('verify.kindMismatch', 'Compare two files or two folders, not a file with a folder.')}</span>}
      <div><Button kind="primary" icon="compare" disabled={!sameKind || run.running} onClick={() => void run.start('compare', { a, b, algorithms: ['sha256'] })}>{t('verify.compare', 'Compare')}</Button></div>
      <RunProgress run={run} />
      {run.done && run.job?.state === 'failed' && <Alert tone="error" icon="error" title={t('verify.compareFailed', 'The comparison could not be completed')}>{run.job.error}</Alert>}
      {run.done && item && !isFolder && (
        <div className={`border ${BO} rounded overflow-x-auto`}>
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}><tr>
              <th className={TH}>{t('verify.colFamily', 'Algorithm Family')}</th>
              <th className={TH}>{t('verify.colScore', 'Result')}</th>
              <th className={TH}>{t('verify.colVerdict', 'Verdict')}</th>
            </tr></thead>
            <tbody className={TBODY}>
              <tr>
                <td className="px-md py-sm font-label text-label-md">{t('verify.crypto', 'Cryptographic (SHA-256)')}</td>
                <td className="px-md py-sm font-mono text-mono-sm tabular-nums">{item.status === 'match' ? t('verify.identical', 'Identical (exact match)') : t('verify.differentDigest', 'Different digests')}</td>
                <td className="px-md py-sm"><StatusBadge status={item.status} /></td>
              </tr>
              {item.detail?.byteDiff && (
                <tr>
                  <td className="px-md py-sm font-label text-label-md">{t('verify.byteLevel', 'Byte-level')}</td>
                  <td className="px-md py-sm font-mono text-mono-sm tabular-nums">
                    {t('verify.byteSummary', '{pct}% of compared bytes identical; {n} bytes differ; first at offset {o}', {
                      pct: item.detail.byteDiff.compared ? (100 * (1 - item.detail.byteDiff.differingBytes / item.detail.byteDiff.compared)).toFixed(4) : '0',
                      n: formatNumber(item.detail.byteDiff.differingBytes, loc),
                      o: item.detail.byteDiff.firstDifference != null ? formatNumber(item.detail.byteDiff.firstDifference, loc) : '—' })}
                    {item.detail.byteDiff.sizeA !== item.detail.byteDiff.sizeB && <div>{t('job.sizesDiffer', 'Sizes differ: A is {a} bytes, B is {b} bytes.', { a: formatNumber(item.detail.byteDiff.sizeA, loc), b: formatNumber(item.detail.byteDiff.sizeB, loc) })}</div>}
                  </td>
                  <td className="px-md py-sm"><Badge tone="info" icon="info">{t('verify.rangesFound', '{n} changed regions', { n: item.detail.byteDiff.ranges.length })}</Badge></td>
                </tr>
              )}
              {item.detail?.fuzzy && (
                <tr data-testid="fuzzy-row">
                  <td className="px-md py-sm font-label text-label-md">{t('verify.fuzzy', 'Similarity (TLSH)')}</td>
                  <td className="px-md py-sm font-body text-label-md">{fuzzySummary(t, item.detail.fuzzy)}</td>
                  <td className="px-md py-sm">{item.detail.fuzzy.verdict
                    ? <Badge tone={tlshVerdictMeta(t, item.detail.fuzzy.verdict).tone}>{tlshVerdictMeta(t, item.detail.fuzzy.verdict).label}</Badge>
                    : <Badge tone="neutral">{t('fuzzy.na', 'Not available')}</Badge>}</td>
                </tr>
              )}
            </tbody>
          </table>
          <div className="px-md py-sm"><a href={href('job', item.jobId)} className={`font-label text-label-md text-primary dark:text-dark-on-surface underline ${FV}`}>{t('verify.openRecordDiff', 'Open full record with byte ranges')}</a></div>
        </div>
      )}
      {run.done && item && !isFolder && item.detail?.image && <ImageComparePanel cmp={item.detail.image} />}
      {run.done && item && !isFolder && item.detail?.video && <VideoComparePanel cmp={item.detail.video} />}
      {run.done && isFolder && run.job && (
        <>
          <div className="flex flex-wrap gap-sm font-label text-label-sm">
            {Object.entries(counts).map(([k, v]) => <Badge key={k} tone={statusMeta(t, k).tone}>{statusMeta(t, k).label}: {formatNumber(v, loc)}</Badge>)}
          </div>
          <FolderTable items={run.items.filter((i) => i.status !== 'match')} total={run.total} jobId={run.job.id} emptyText={t('verify.foldersIdentical', 'Every file in A has an identical file at the same place in B.')} />
        </>
      )}
    </div>
  );
}

function FolderTable({ items, total, jobId, emptyText }: { items: Item[]; total: number; jobId: number; emptyText: string }) {
  const t = useT();
  return (
    <div className={`border ${BO} rounded overflow-x-auto`}>
      {items.length === 0 ? <p className={`p-md font-body text-body-md ${T2}`}>{emptyText}</p> : (
        <table className="w-full text-left border-collapse">
          <thead className={THEAD}><tr><th className={TH}>{t('verify.colRel', 'Relative Path')}</th><th className={TH}>{t('verify.colState', 'State')}</th></tr></thead>
          <tbody className={TBODY}>
            {items.slice(0, 200).map((i) => (
              <tr key={i.id}><td className="px-md py-sm font-mono text-mono-sm break-all">{i.rel || i.path}{i.error && <div className="font-label text-label-sm text-error">{i.error}</div>}</td><td className="px-md py-sm"><StatusBadge status={i.status} /></td></tr>
            ))}
          </tbody>
        </table>
      )}
      <div className={`px-md py-sm border-t ${BO}`}><a href={href('job', jobId)} className={`font-label text-label-md text-primary dark:text-dark-on-surface underline ${FV}`}>{t('verify.allResults', 'Open all {n} results', { n: total })}</a></div>
    </div>
  );
}

function ManifestTab() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const algorithms = useApp((s) => s.algorithms);
  const [manifest, setManifest] = useState('');
  const [info, setInfo] = useState<ManifestInfo | null>(null);
  const [infoError, setInfoError] = useState('');
  const [base, setBase] = useState('');
  const [algo, setAlgo] = useState('');
  const [detectNew, setDetectNew] = useState(true);
  const run = useJobRun();
  useEffect(() => {
    setInfo(null);
    setInfoError('');
    if (!manifest) return;
    void call<ManifestInfo>('manifest.inspect', { path: manifest, ...(algo ? { algorithm: algo } : {}) })
      .then((i) => { setInfo(i); setBase((b) => b || i.baseDir); })
      .catch((e) => setInfoError(errorMessage(e)));
  }, [manifest, algo]);
  const pick = async () => {
    const r = await native<string[]>('dialog.open', { kind: 'manifest' });
    if (r[0]) { setManifest(r[0]); setBase(''); run.reset(); }
  };
  const pickBase = async () => {
    const r = await native<string[]>('dialog.open', { kind: 'folder' });
    if (r[0]) setBase(r[0]);
  };
  const counts: Record<string, number> = run.job?.summary?.counts ?? {};
  return (
    <div className={`${SURF} p-lg flex flex-col gap-md`}>
      <div className="grid grid-cols-1 md:grid-cols-2 gap-md">
        <div className="flex flex-col gap-xs">
          <span className={`font-label text-label-md ${T1}`}>{t('verify.manifest', 'Checksum file (manifest)')}</span>
          <div className={`min-h-[44px] px-md py-sm rounded ${SUBTLE} border ${BO} flex items-center justify-between gap-sm`}>
            <span className={`font-label text-label-md ${manifest ? T1 : T2} break-all`}>{manifest || t('verify.manifestHint', '.sha256, .md5, .sfv, hashdeep, BSD-style or HashVault CSV')}</span>
            <button type="button" onClick={() => void pick()} className={`font-label text-label-sm text-primary dark:text-dark-on-surface hover:underline shrink-0 min-h-[36px] ${FV}`}>{manifest ? t('verify.change', 'Change') : t('verify.chooseFile', 'Choose file')}</button>
          </div>
        </div>
        <div className="flex flex-col gap-xs">
          <span className={`font-label text-label-md ${T1}`}>{t('verify.baseDir', 'Folder the listed paths are relative to')}</span>
          <div className={`min-h-[44px] px-md py-sm rounded ${SUBTLE} border ${BO} flex items-center justify-between gap-sm`}>
            <span className={`font-mono text-mono-sm ${base ? T1 : T2} break-all`}>{base || '—'}</span>
            <button type="button" disabled={!manifest} onClick={() => void pickBase()} className={`font-label text-label-sm text-primary dark:text-dark-on-surface hover:underline shrink-0 min-h-[36px] disabled:opacity-50 ${FV}`}>{t('verify.change', 'Change')}</button>
          </div>
        </div>
      </div>
      {infoError && <Alert tone="error" icon="error" title={t('verify.manifestUnreadable', 'This checksum file could not be read')}>{infoError}</Alert>}
      {info && (
        <div className={`p-md rounded ${SUBTLE} border ${BO} flex flex-col gap-xs font-body text-label-md ${T1}`}>
          <div>{t('verify.manifestInfo', '{n} entries · format: {f} · algorithms: {a}', { n: formatNumber(info.entries, loc), f: info.format.toUpperCase(), a: info.algorithms.map((k) => algorithms.find((x) => x.key === k)?.name ?? k).join(', ') })}</div>
          {info.warnings.slice(0, 5).map((w, i) => <div key={i} className="text-warning font-label text-label-sm"><Icon name="warning" size={16} /> {w}</div>)}
          <div className="flex flex-wrap items-center gap-md mt-xs">
            <label className="inline-flex items-center gap-xs font-label text-label-md"><input type="checkbox" className="text-primary" checked={detectNew} onChange={(e) => setDetectNew(e.target.checked)} />{t('verify.detectNew', 'Also list files in the folder that the checksum file does not mention')}</label>
            <label htmlFor="mf-algo" className={`font-label text-label-sm ${T2}`}>{t('verify.algorithm', 'Algorithm:')}</label>
            <select id="mf-algo" value={algo} onChange={(e) => setAlgo(e.target.value)} className={`${INPUT} min-h-[36px] px-sm font-label text-label-md`}>
              <option value="">{t('verify.algoAuto', 'Detect automatically')}</option>
              {algorithms.filter((a) => !a.keyed).map((a) => <option key={a.key} value={a.key}>{a.name}</option>)}
            </select>
          </div>
        </div>
      )}
      <div><Button kind="primary" icon="fact_check" disabled={!info || run.running} onClick={() => void run.start('verify_manifest', { manifest, baseDir: base, detectNew, ...(algo ? { algorithm: algo } : {}) })}>{t('verify.audit', 'Audit Folder')}</Button></div>
      <RunProgress run={run} />
      {run.done && run.job?.state === 'failed' && <Alert tone="error" icon="error" title={t('verify.auditFailed', 'The audit could not be completed')}>{run.job.error}</Alert>}
      {run.done && run.job?.state === 'completed' && (
        <>
          <div className="flex flex-wrap items-center justify-between gap-md">
            <div>
              <h2 className={`font-title text-title-lg ${T1} break-all`}>{t('verify.auditTitle', 'Manifest Audit: {dir}', { dir: base })}</h2>
              <p className={`font-body text-label-md ${T2}`}>{t('verify.checkedAgainst', 'Checked against')} <span className="font-mono">{baseName(manifest)}</span></p>
            </div>
            <div className="flex flex-wrap gap-sm font-label text-label-sm">
              <span className="px-sm py-xs rounded-sm bg-success-container text-on-success-container">{t('verify.ok', 'OK: {n}', { n: counts.match ?? 0 })}</span>
              <span className="px-sm py-xs rounded-sm bg-error-container text-on-error-container">{t('verify.modified', 'Modified: {n}', { n: counts.mismatch ?? 0 })}</span>
              <span className="px-sm py-xs rounded-sm bg-warning-container text-on-warning-container">{t('verify.missingN', 'Missing: {n}', { n: counts.missing ?? 0 })}</span>
              <span className="px-sm py-xs rounded-sm bg-info-container text-on-info-container">{t('verify.newN', 'New: {n}', { n: counts.new ?? 0 })}</span>
              {(counts.error ?? 0) > 0 && <span className="px-sm py-xs rounded-sm bg-error-container text-on-error-container">{t('verify.errorsN', 'Errors: {n}', { n: counts.error })}</span>}
            </div>
          </div>
          <FolderTable items={[...run.items].sort((x, y) => Number(x.status === 'match') - Number(y.status === 'match'))} total={run.total} jobId={run.job.id} emptyText={t('verify.noEntries', 'No entries.')} />
        </>
      )}
    </div>
  );
}

export function Verify({ tab, path }: { tab?: string; path?: string }) {
  const t = useT();
  const [active, setActive] = useState<'expected' | 'compare' | 'manifest'>(tab === 'compare' ? 'compare' : tab === 'manifest' ? 'manifest' : 'expected');
  useEffect(() => {
    if (tab === 'compare' || tab === 'manifest' || tab === 'expected') setActive(tab);
  }, [tab]);
  const tabs = [
    { id: 'expected' as const, label: t('verify.tab1', '1. Expected Hash Check') },
    { id: 'compare' as const, label: t('verify.tab2', '2. Compare Two Items') },
    { id: 'manifest' as const, label: t('verify.tab3', '3. Folder vs. Manifest') },
  ];
  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('verify.title', 'Verify & Compare') }]}
        title={t('verify.title', 'Verify & Compare')}
        subtitle={t('verify.subtitle', 'Verify a file against an expected hash, compare two items side by side, or audit an entire folder against a manifest.')} />
      <div className="w-full flex flex-col gap-md">
        <div role="tablist" aria-label={t('verify.tabsAria', 'Verification modes')} className={`flex flex-wrap border-b ${BO} gap-md`}>
          {tabs.map((x) => (
            <button key={x.id} role="tab" type="button" aria-selected={active === x.id} tabIndex={active === x.id ? 0 : -1} onClick={() => setActive(x.id)}
              className={`inline-flex items-center gap-sm min-h-[44px] px-md border-b-2 font-label text-label-lg ${FV} ${active === x.id ? 'border-primary text-primary dark:text-dark-on-surface' : `border-transparent ${T2} hover:text-light-on-surface`}`}>
              {x.label}
            </button>
          ))}
        </div>
        <div role="tabpanel" hidden={active !== 'expected'}><ExpectedTab initialPath={path ?? ''} /></div>
        <div role="tabpanel" hidden={active !== 'compare'}><CompareTab /></div>
        <div role="tabpanel" hidden={active !== 'manifest'}><ManifestTab /></div>
      </div>
    </>
  );
}
