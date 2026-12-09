import { useEffect, useState } from 'react';
import { call, errorMessage, native } from '../api/client';
import type { Job } from '../api/types';
import { PageHeader } from '../components/Shell';
import { Button, EmptyState, FV, INPUT, Pager, SURF, StatusBadge, T1, T2, TBODY, TH, THEAD } from '../components/ui';
import { locale, useT } from '../i18n';
import { formatNumber, utcString } from '../lib/format';
import { jobKindLabel, jobTitle, jobVerdict } from '../lib/jobs';
import { href } from '../router';
import { useApp } from '../store/app';

const PAGE = 25;

export function Reports() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const cases = useApp((s) => s.cases);
  const activeCase = useApp((s) => s.prefs.activeCaseId);
  const jobEvents = useApp((s) => s.jobEvents);
  const toast = useApp((s) => s.toast);
  const [caseId, setCaseId] = useState<string>(activeCase != null ? String(activeCase) : '');
  const [offset, setOffset] = useState(0);
  const [data, setData] = useState<{ jobs: Job[]; total: number } | null>(null);
  const [busy, setBusy] = useState<string>('');

  useEffect(() => {
    let c = false;
    void call<{ jobs: Job[]; total: number }>('job.list', { offset, limit: PAGE, state: 'completed', ...(caseId ? { caseId: Number(caseId) } : {}) })
      .then((r) => !c && setData(r))
      .catch((e) => toast('error', errorMessage(e)));
    return () => {
      c = true;
    };
  }, [caseId, offset, jobEvents, toast]);

  const run = async (j: Job, what: 'pdf' | 'dfxml' | 'csv' | 'json') => {
    const key = `${j.id}:${what}`;
    setBusy(key);
    try {
      const name = `${j.displayId} ${jobTitle(j, t)}`.slice(0, 150);
      const r = what === 'pdf'
        ? await native<{ path: string } | null>('report.pdf', { jobId: j.id, suggestedName: `${name} report` })
        : await native<{ path: string } | null>('export.save', { jobId: j.id, format: what, suggestedName: name });
      if (r) toast('success', t('reports.saved', 'Saved {path}', { path: r.path }));
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setBusy('');
    }
  };

  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.reports', 'Reports') }]}
        title={t('reports.title', 'Reports')}
        subtitle={t('reports.subtitle', 'Export a completed job as a printable PDF report (with examiner, environment, audit-chain status and every digest), as DFXML for other forensic tools, or as CSV / JSON.')} />
      <div className="flex flex-wrap items-center gap-sm">
        <label htmlFor="report-case" className={`font-label text-label-md ${T1}`}>{t('reports.case', 'Case:')}</label>
        <select id="report-case" value={caseId} onChange={(e) => { setCaseId(e.target.value); setOffset(0); }} className={`${INPUT} font-label text-label-md`}>
          <option value="">{t('reports.allCases', 'All jobs')}</option>
          {cases.map((c) => <option key={c.id} value={c.id}>{c.code} — {c.title}{c.archived ? ` (${t('cases.archived', 'Archived')})` : ''}</option>)}
        </select>
      </div>
      <section className={`${SURF} overflow-x-auto`} aria-label={t('reports.title', 'Reports')}>
        {data && data.jobs.length === 0 ? (
          <EmptyState icon="description" text={t('reports.none', 'No completed jobs yet. Reports can be made once a job has finished.')} />
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}><tr>
              <th className={TH}>{t('batch.colId', 'Job ID')}</th>
              <th className={TH}>{t('batch.colJob', 'Job')}</th>
              <th className={TH}>{t('reports.finished', 'Finished (UTC)')}</th>
              <th className={TH}>{t('reports.items', 'Files')}</th>
              <th className={TH}>{t('batch.colStatus', 'Status')}</th>
              <th className={TH}>{t('reports.export', 'Export')}</th>
            </tr></thead>
            <tbody className={TBODY}>
              {data?.jobs.map((j) => (
                <tr key={j.id} className="align-top">
                  <td className="px-md py-sm"><a href={href('job', j.id)} className={`font-mono text-mono-sm text-primary dark:text-dark-on-surface underline ${FV}`}>{j.displayId}</a></td>
                  <td className="px-md py-sm">
                    <div className={`font-label text-label-md ${T1} break-all`}>{jobTitle(j, t)}</div>
                    <div className={`font-body text-label-sm ${T2}`}>{jobKindLabel(j.kind, t)}</div>
                  </td>
                  <td className={`px-md py-sm font-mono text-mono-sm ${T2} whitespace-nowrap`}>{utcString(j.finishedUtc, false)}</td>
                  <td className="px-md py-sm font-mono text-mono-sm tabular-nums">{formatNumber(j.filesDone, loc)}</td>
                  <td className="px-md py-sm"><StatusBadge status={jobVerdict(j)} /></td>
                  <td className="px-md py-sm">
                    <div className="flex flex-wrap gap-xs">
                      <Button kind="primary" icon="picture_as_pdf" disabled={!!busy} onClick={() => void run(j, 'pdf')}>{busy === `${j.id}:pdf` ? t('reports.working', 'Working…') : 'PDF'}</Button>
                      <Button icon="code" disabled={!!busy} onClick={() => void run(j, 'dfxml')}>DFXML</Button>
                      <Button icon="table" disabled={!!busy} onClick={() => void run(j, 'csv')}>CSV</Button>
                      <Button icon="data_object" disabled={!!busy} onClick={() => void run(j, 'json')}>JSON</Button>
                    </div>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </section>
      {data && <Pager offset={offset} limit={PAGE} total={data.total} onChange={setOffset} />}
      <p className={`font-body text-label-md ${T2}`}>{t('reports.checksumHint', 'Checksum files (.sha256, .md5 …) for one algorithm can be exported from the job’s own page.')}</p>
    </>
  );
}
