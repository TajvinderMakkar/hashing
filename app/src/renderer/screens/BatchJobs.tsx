import { useEffect, useState } from 'react';
import { call, errorMessage } from '../api/client';
import type { Job } from '../api/types';
import { PageHeader } from '../components/Shell';
import { Button, EmptyState, FV, Modal, Pager, ProgressBar, SURF, StatusBadge, T1, T2, TBODY, TH, THEAD } from '../components/ui';
import { locale, useT } from '../i18n';
import { formatBytes, formatNumber, utcString } from '../lib/format';
import { jobKindLabel, jobTitle, jobVerdict } from '../lib/jobs';
import { href } from '../router';
import { useApp } from '../store/app';

const PAGE = 50;
const FILTERS = ['', 'running', 'queued', 'paused', 'interrupted', 'completed', 'cancelled', 'failed', 'mismatch'] as const;

export function BatchJobs({ filter: initial }: { filter?: string }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const live = useApp((s) => s.live);
  const jobEvents = useApp((s) => s.jobEvents);
  const cases = useApp((s) => s.cases);
  const toast = useApp((s) => s.toast);
  const [filter, setFilter] = useState<string>(initial && (FILTERS as readonly string[]).includes(initial) ? initial : '');
  const [offset, setOffset] = useState(0);
  const [data, setData] = useState<{ jobs: Job[]; total: number } | null>(null);
  const [error, setError] = useState('');
  const [confirmDelete, setConfirmDelete] = useState<Job | null>(null);
  const [tick, setTick] = useState(0);

  useEffect(() => setFilter(initial && (FILTERS as readonly string[]).includes(initial) ? initial : ''), [initial]);
  useEffect(() => {
    let c = false;
    // "mismatch" is a verdict, not a job state: list completed jobs and keep those with mismatches.
    const state = filter === 'mismatch' ? 'completed' : filter;
    const req = filter === 'mismatch' ? { limit: 500 } : { offset, limit: PAGE };
    call<{ jobs: Job[]; total: number }>('job.list', { ...req, ...(state ? { state } : {}) })
      .then((r) => {
        if (c) return;
        if (filter === 'mismatch') {
          const jobs = r.jobs.filter((j) => j.mismatches > 0 || (j.summary?.counts?.mismatch ?? 0) > 0);
          setData({ jobs: jobs.slice(offset, offset + PAGE), total: jobs.length });
        } else setData(r);
        setError('');
      })
      .catch((e) => !c && setError(errorMessage(e)));
    return () => {
      c = true;
    };
  }, [filter, offset, jobEvents, tick]);

  const act = async (method: 'job.pause' | 'job.resume' | 'job.cancel' | 'job.resumeInterrupted' | 'job.delete', j: Job) => {
    try {
      await call(method, { jobId: j.id });
      setTick((x) => x + 1);
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const filterLabel = (f: string) =>
    f === '' ? t('batch.all', 'All') : f === 'mismatch' ? t('batch.withMismatch', 'With mismatches') : t(`state.${f}`, f.charAt(0).toUpperCase() + f.slice(1));

  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.batch', 'Batch Jobs') }]}
        title={t('batch.title', 'Batch Jobs')}
        subtitle={t('batch.subtitle', 'Every job this computer has run, newest first. Running jobs can be paused or cancelled; jobs interrupted by a crash or shutdown can be resumed.')}
        actions={<Button kind="primary" icon="add" onClick={() => (location.hash = href('new'))}>{t('dash.newJob', 'New Hash Job')}</Button>} />
      <div role="group" aria-label={t('batch.filterAria', 'Filter by state')} className="flex flex-wrap gap-sm">
        {FILTERS.map((f) => (
          <button key={f || 'all'} type="button" aria-pressed={filter === f} onClick={() => { setFilter(f); setOffset(0); }}
            className={`min-h-[36px] px-md rounded-full border font-label text-label-md ${FV} ${filter === f ? 'bg-primary text-on-primary border-primary' : `border-light-outline dark:border-dark-outline ${T1}`}`}>
            {filterLabel(f)}
          </button>
        ))}
      </div>
      {error && <p className="font-label text-label-md text-error">{error}</p>}
      <section className={`${SURF} overflow-x-auto`} aria-label={t('batch.title', 'Batch Jobs')}>
        {data && data.jobs.length === 0 ? (
          <EmptyState icon="layers" text={filter ? t('batch.noneFiltered', 'No jobs match this filter.') : t('batch.none', 'No jobs yet. Start one from New Hash Job.')} />
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}>
              <tr>
                <th className={TH}>{t('batch.colId', 'Job ID')}</th>
                <th className={TH}>{t('batch.colJob', 'Job')}</th>
                <th className={TH}>{t('batch.colCase', 'Case')}</th>
                <th className={TH}>{t('batch.colCreated', 'Created (UTC)')}</th>
                <th className={TH}>{t('batch.colProgress', 'Progress')}</th>
                <th className={TH}>{t('batch.colStatus', 'Status')}</th>
                <th className={TH}><span className="sr-only">{t('batch.colActions', 'Actions')}</span></th>
              </tr>
            </thead>
            <tbody className={TBODY}>
              {data?.jobs.map((j0) => {
                const l = live[j0.id];
                const j: Job = l ? { ...j0, state: l.state, filesDone: l.filesDone, filesTotal: l.filesTotal, bytesDone: l.bytesDone, bytesTotal: l.bytesTotal } : j0;
                const c = cases.find((x) => x.id === j.caseId);
                const active = ['running', 'queued', 'paused'].includes(j.state);
                return (
                  <tr key={j.id} className="align-top">
                    <td className="px-md py-sm"><a href={href('job', j.id)} className={`font-mono text-mono-sm text-primary dark:text-dark-on-surface underline ${FV}`}>{j.displayId}</a></td>
                    <td className="px-md py-sm">
                      <div className={`font-label text-label-md ${T1} break-all`}>{jobTitle(j, t)}</div>
                      <div className={`font-body text-label-sm ${T2}`}>{jobKindLabel(j.kind, t)}</div>
                    </td>
                    <td className={`px-md py-sm font-label text-label-md ${T2}`}>{c ? c.code : '—'}</td>
                    <td className={`px-md py-sm font-mono text-mono-sm ${T2} whitespace-nowrap`}>{utcString(j.createdUtc, false)}</td>
                    <td className="px-md py-sm min-w-[180px]">
                      <div className={`font-label text-label-sm ${T2} tabular-nums`}>
                        {t('batch.filesOf', '{done} / {total} files', { done: formatNumber(j.filesDone, loc), total: formatNumber(j.filesTotal, loc) })} · {formatBytes(j.bytesDone, loc)}
                      </div>
                      {active && <ProgressBar value={j.bytesTotal > 0 ? j.bytesDone / j.bytesTotal : 0} label={t('job.progressLabel', 'Progress')} />}
                    </td>
                    <td className="px-md py-sm"><StatusBadge status={jobVerdict(j)} /></td>
                    <td className="px-md py-sm">
                      <div className="flex flex-wrap gap-xs justify-end">
                        {j.state === 'running' && <Button icon="pause" onClick={() => void act('job.pause', j)} label={t('job.pause', 'Pause')} />}
                        {j.state === 'paused' && <Button icon="play_arrow" onClick={() => void act('job.resume', j)} label={t('job.resume', 'Resume')} />}
                        {j.state === 'interrupted' && <Button icon="replay" onClick={() => void act('job.resumeInterrupted', j)}>{t('job.resumeInterrupted', 'Resume')}</Button>}
                        {active && <Button icon="stop" kind="danger" onClick={() => void act('job.cancel', j)} label={t('job.cancel', 'Cancel')} />}
                        {!active && <Button icon="delete" kind="ghost" onClick={() => setConfirmDelete(j)} label={t('batch.delete', 'Delete job record')} />}
                      </div>
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
      </section>
      {data && <Pager offset={offset} limit={PAGE} total={data.total} onChange={setOffset} />}
      {confirmDelete && (
        <Modal title={t('batch.deleteTitle', 'Delete job {id}?', { id: confirmDelete.displayId })} onClose={() => setConfirmDelete(null)}
          footer={<>
            <Button kind="ghost" onClick={() => setConfirmDelete(null)}>{t('common.cancel', 'Cancel')}</Button>
            <Button kind="danger" icon="delete" onClick={() => { void act('job.delete', confirmDelete); setConfirmDelete(null); }}>{t('batch.deleteConfirm', 'Delete record')}</Button>
          </>}>
          <p className={`font-body text-body-md ${T2}`}>{t('batch.deleteText', 'This removes the job and its results from HashVault. Your files are not touched. The deletion itself is recorded in the audit log and cannot be undone.')}</p>
        </Modal>
      )}
    </>
  );
}
