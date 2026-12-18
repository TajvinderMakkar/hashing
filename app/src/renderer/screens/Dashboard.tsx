import { useEffect, useState } from 'react';
import { call } from '../api/client';
import type { Item, Job, Library, Stats } from '../api/types';
import { PageHeader } from '../components/Shell';
import { BO, Badge, EmptyState, FV, Icon, SURF, StatusBadge, T1, T2, TBODY, TH, THEAD } from '../components/ui';
import { locale, useT } from '../i18n';
import { formatBytes, formatNumber, localMidnightUtcMs, shortHash, utcTime } from '../lib/format';
import { jobAlgorithms, jobTitle, jobVerdict } from '../lib/jobs';
import { href } from '../router';
import { useApp } from '../store/app';

interface RecentRow {
  job: Job;
  digest?: string;
  algo?: string;
}

function StatCard({ title, icon, iconClass, value, valueClass, children }: { title: string; icon: string; iconClass: string; value: string; valueClass?: string; children: React.ReactNode }) {
  return (
    <article className={`${SURF} h-full p-lg flex flex-col justify-between gap-sm transition-colors duration-state-change`}>
      <header className="flex items-center justify-between gap-sm">
        <h2 className={`font-label text-label-md ${T2}`}>{title}</h2>
        <Icon name={icon} className={iconClass} />
      </header>
      <div className="flex items-baseline justify-between gap-sm flex-wrap">
        <p className={`font-headline text-headline-lg tabular-nums ${valueClass ?? T1}`}>{value}</p>
        {children}
      </div>
    </article>
  );
}

function QuickAction({ to, icon, title, text }: { to: string; icon: string; title: string; text: string }) {
  return (
    <a href={to} className={`${SURF} h-full hover:border-primary hover:shadow-sm hover:-translate-y-px p-lg flex items-start gap-md transition-[border-color,background-color,box-shadow,transform] duration-state-change ${FV} focus-visible:outline-offset-2`}>
      <Icon name={icon} size={28} className="text-primary dark:text-dark-on-surface mt-xs" />
      <div>
        <h3 className={`font-title text-title-lg ${T1}`}>{title}</h3>
        <p className={`font-body text-label-md ${T2} mt-xs`}>{text}</p>
      </div>
    </a>
  );
}

function HealthRow({ icon, iconClass, label, value, last, mono }: { icon: string; iconClass: string; label: string; value: string; last?: boolean; mono?: boolean }) {
  return (
    <div className={`flex items-center justify-between gap-sm ${last ? '' : `pb-sm border-b ${BO}`}`}>
      <div className="flex items-center gap-sm">
        <Icon name={icon} className={iconClass} />
        <span className={`font-label text-label-md ${T1}`}>{label}</span>
      </div>
      <span className={`${mono ? 'font-mono text-mono-sm' : 'font-label text-label-sm'} ${T2} tabular-nums text-right`}>{value}</span>
    </div>
  );
}

export function Dashboard() {
  const t = useT();
  const lang = useApp((s) => s.prefs.lang);
  const loc = locale(lang);
  const jobEvents = useApp((s) => s.jobEvents);
  const ready = useApp((s) => s.engineStatus.state === 'ready');
  const info = useApp((s) => s.engineInfo);
  const algorithms = useApp((s) => s.algorithms);
  const [stats, setStats] = useState<Stats | null>(null);
  const [recent, setRecent] = useState<RecentRow[] | null>(null);
  const [libs, setLibs] = useState<Library[]>([]);

  useEffect(() => {
    if (!ready) return;
    let cancelled = false;
    (async () => {
      const [s, list, l] = await Promise.all([
        call<Stats>('db.stats', { sinceUtc: localMidnightUtcMs() }),
        call<{ jobs: Job[] }>('job.list', { limit: 5 }),
        call<Library[]>('libraries.list').catch(() => [] as Library[]),
      ]);
      const rows: RecentRow[] = await Promise.all(
        list.jobs.map(async (job) => {
          if (job.kind === 'library_import') return { job };
          try {
            const r = await call<{ items: Item[] }>('job.results', { jobId: job.id, limit: 1 });
            const it = r.items[0];
            const algos = jobAlgorithms(job);
            const key = algos.find((a) => it?.digests?.[a]) ?? Object.keys(it?.digests ?? {})[0];
            return { job, digest: key ? it!.digests[key] : undefined, algo: key };
          } catch {
            return { job };
          }
        }),
      );
      if (!cancelled) {
        setStats(s);
        setRecent(rows);
        setLibs(l);
      }
    })().catch(() => undefined);
    return () => {
      cancelled = true;
    };
  }, [ready, jobEvents]);

  const algoName = (k?: string) => algorithms.find((a) => a.key === k)?.name ?? k?.toUpperCase() ?? '—';
  const openssl = info?.libraries.find((l) => l.name === 'OpenSSL');
  const libEntries = libs.reduce((n, l) => n + l.entries, 0);

  return (
    <>
      <PageHeader
        crumbs={[{ label: t('nav.dashboard', 'Dashboard') }, { label: t('dash.overview', 'Overview') }]}
        title={t('dash.title', 'Integrity Verification Dashboard')}
        subtitle={t('dash.subtitle', 'Monitor active evidence hashing jobs, review integrity mismatches, or start a new verification.')}
        actions={
          <a href={href('new')} className={`inline-flex items-center justify-center gap-sm min-h-[44px] px-md py-sm rounded bg-primary hover:bg-primary-hover text-on-primary font-label text-label-lg transition-colors duration-state-change ${FV} focus-visible:outline-offset-2`}>
            <Icon name="fingerprint" />
            <span>{t('dash.cta', 'Hash a File')}</span>
          </a>
        }
      />

      <section aria-label={t('dash.summaryAria', "Today's summary metrics")} className="grid grid-cols-2 lg:grid-cols-4 gap-md items-stretch">
        <StatCard title={t('dash.jobsToday', 'Jobs Today')} icon="work_history" iconClass="text-primary dark:text-dark-on-surface" value={formatNumber(stats?.jobsToday.total, loc)}>
          <p className={`font-body text-label-md ${T2} mt-xs w-full`}>
            {stats ? t('dash.jobsDetail', '{c} completed, {q} queued or running', { c: stats.jobsToday.completed, q: stats.jobsToday.active }) : '—'}
          </p>
        </StatCard>
        <StatCard title={t('dash.filesHashed', 'Files Hashed')} icon="folder_check" iconClass="text-primary dark:text-dark-on-surface" value={formatNumber(stats?.filesToday.count, loc)}>
          <p className={`font-body text-label-md ${T2} mt-xs w-full`}>{stats ? t('dash.bytesDetail', '{b} verified locally', { b: formatBytes(stats.filesToday.bytes, loc) }) : '—'}</p>
        </StatCard>
        <StatCard title={t('dash.mismatches', 'Mismatches Found')} icon="error" iconClass="text-error" value={formatNumber(stats?.unacknowledgedMismatches, loc)} valueClass={stats?.unacknowledgedMismatches ? 'text-error' : T1}>
          {stats && (stats.unacknowledgedMismatches > 0
            ? <a href={href('batch', undefined, { filter: 'mismatch' })} className={FV}><Badge tone="error" icon="cancel">{t('dash.actionNeeded', 'Action Needed')}</Badge></a>
            : <Badge tone="success" icon="check_circle">{t('dash.noneOpen', 'None open')}</Badge>)}
        </StatCard>
        <StatCard title={t('dash.pending', 'Pending Verifications')} icon="pending_actions" iconClass="text-warning" value={formatNumber(stats?.pendingReview, loc)}>
          {stats && (stats.pendingReview > 0
            ? <Badge tone="warning" icon="warning">{t('dash.awaitingAck', 'Awaiting acknowledgement')}</Badge>
            : <Badge tone="success" icon="check_circle">{t('dash.nonePending', 'Nothing pending')}</Badge>)}
        </StatCard>
      </section>

      <section aria-label={t('dash.quickAria', 'Quick actions')} className="grid grid-cols-1 md:grid-cols-3 gap-md items-stretch">
        <QuickAction to={href('new')} icon="upload_file" title={t('dash.qaHash', 'Hash a file')} text={t('dash.qaHashText', 'Create a cryptographic fingerprint for files, folders, disk images, or archives.')} />
        <QuickAction to={href('verify')} icon="verified_user" title={t('dash.qaVerify', 'Verify a hash')} text={t('dash.qaVerifyText', 'Check if a file matches an expected SHA-256 or a checksum file.')} />
        <QuickAction to={href('verify', undefined, { tab: 'compare' })} icon="compare" title={t('dash.qaCompare', 'Compare two items')} text={t('dash.qaCompareText', 'Find exactly which bytes differ between two files, or which files differ between two folders.')} />
      </section>

      <div className="grid grid-cols-1 lg:grid-cols-3 gap-lg items-start">
        <section aria-label={t('dash.recentAria', 'Recent hash jobs')} className="lg:col-span-2 flex flex-col gap-sm">
          <div className="flex items-center justify-between">
            <h2 className={`font-headline text-headline-md ${T1}`}>{t('dash.recent', 'Recent Hash Jobs')}</h2>
            <a href={href('batch')} className={`font-label text-label-md text-primary dark:text-dark-on-surface hover:underline min-h-[44px] inline-flex items-center px-xs ${FV}`}>{t('dash.viewAll', 'View all results')}</a>
          </div>
          <div className={`${SURF} overflow-x-auto`}>
            {recent && recent.length === 0 ? (
              <EmptyState icon="inventory_2" text={t('dash.noJobs', 'No jobs yet. Hash a file to create the first record.')}
                action={<a href={href('new')} className={`inline-flex items-center gap-sm min-h-[44px] px-md rounded bg-primary text-on-primary font-label text-label-md ${FV}`}><Icon name="fingerprint" />{t('dash.cta', 'Hash a File')}</a>} />
            ) : (
              <table className="w-full text-left border-collapse">
                <thead className={THEAD}>
                  <tr>
                    <th scope="col" className={TH}>{t('dash.colFile', 'Evidence / File')}</th>
                    <th scope="col" className={TH}>{t('dash.colAlgo', 'Algorithm')}</th>
                    <th scope="col" className={TH}>{t('dash.colDigest', 'Primary Digest')}</th>
                    <th scope="col" className={TH}>{t('dash.colStatus', 'Status')}</th>
                  </tr>
                </thead>
                <tbody className={TBODY}>
                  {(recent ?? []).map(({ job, digest, algo }) => (
                    <tr key={job.id} className="transition-colors duration-state-change hover:bg-light-surface-subtle/50 dark:hover:bg-dark-surface-subtle/50">
                      <td className="px-md py-md">
                        <a href={href('job', job.id)} className={`font-label text-label-md ${T1} hover:underline ${FV} break-all`}>{jobTitle(job, t)}</a>
                        <div className={`font-body text-label-sm ${T2} tabular-nums`}>{formatBytes(job.bytesTotal, loc)} • {utcTime(job.finishedUtc ?? job.startedUtc ?? job.createdUtc)} • {job.displayId}</div>
                      </td>
                      <td className={`px-md py-md font-label text-label-md ${T2}`}>{algo ? algoName(algo) : '—'}</td>
                      <td className={`px-md py-md font-mono text-mono-sm ${T1} tabular-nums whitespace-nowrap`}>{digest ? shortHash(digest) : '—'}</td>
                      <td className="px-md py-md"><StatusBadge status={jobVerdict(job)} /></td>
                    </tr>
                  ))}
                </tbody>
              </table>
            )}
          </div>
        </section>

        <section aria-label={t('dash.healthAria', 'System health')} className="flex flex-col gap-sm">
          <h2 className={`font-headline text-headline-md ${T1}`}>{t('dash.health', 'System Health')}</h2>
          <article className={`${SURF} p-lg flex flex-col gap-md`}>
            <HealthRow icon="verified" iconClass="text-success" label={t('dash.cryptoLib', 'Crypto library')} value={openssl ? `OpenSSL ${openssl.version}` : '—'} />
            <HealthRow icon="memory" iconClass="text-primary dark:text-dark-on-surface" label={t('dash.hwEngine', 'Hardware Engine')} value={info ? t('dash.threads', '{n} Threads · {simd}', { n: info.cpu.threads, simd: info.cpu.simd }) : '—'} mono />
            <HealthRow icon="database" iconClass="text-primary dark:text-dark-on-surface" label={t('dash.libraries', 'Hash Libraries')}
              value={libs.length ? t('dash.libsLoaded', '{n} loaded · {e} hashes', { n: libs.length, e: formatNumber(libEntries, loc) }) : t('dash.libsNone', 'None imported')} />
            <HealthRow icon="storage" iconClass="text-primary dark:text-dark-on-surface" label={t('dash.hashDb', 'Hash database')}
              value={stats ? t('dash.hashDbValue', '{d} digests · {c} cached', { d: formatNumber(stats.digestRecords, loc), c: formatNumber(stats.cacheEntries, loc) }) : '—'} />
            <HealthRow icon="wifi_off" iconClass="text-info" label={t('dash.network', 'Network use')} value={t('dash.networkNone', 'None (HashVault never connects)')} last />
          </article>
        </section>
      </div>
    </>
  );
}
