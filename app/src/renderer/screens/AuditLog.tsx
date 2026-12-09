import { useEffect, useState } from 'react';
import { call, errorMessage } from '../api/client';
import type { AuditEntry } from '../api/types';
import { PageHeader } from '../components/Shell';
import { Alert, Button, EmptyState, Pager, SURF, T1, T2, TBODY, TH, THEAD } from '../components/ui';
import { useT } from '../i18n';
import { group8, localTime, utcString } from '../lib/format';
import { href } from '../router';

const PAGE = 100;

interface ChainResult {
  valid: boolean;
  entries: number;
  head?: string;
  brokenAt?: number;
  reason?: string;
}

function detailText(d: Record<string, unknown>): string {
  return Object.entries(d)
    .map(([k, v]) => `${k}: ${typeof v === 'string' ? v : JSON.stringify(v)}`)
    .join(' · ');
}

export function AuditLog() {
  const t = useT();
  const [offset, setOffset] = useState(0);
  const [data, setData] = useState<{ entries: AuditEntry[]; total: number } | null>(null);
  const [chain, setChain] = useState<ChainResult | null>(null);
  const [checking, setChecking] = useState(false);
  const [error, setError] = useState('');

  useEffect(() => {
    let c = false;
    call<{ entries: AuditEntry[]; total: number }>('audit.list', { offset, limit: PAGE })
      .then((r) => !c && setData(r))
      .catch((e) => !c && setError(errorMessage(e)));
    return () => {
      c = true;
    };
  }, [offset]);

  const verify = async () => {
    setChecking(true);
    try {
      setChain(await call<ChainResult>('audit.verify'));
    } catch (e) {
      setError(errorMessage(e));
    } finally {
      setChecking(false);
    }
  };
  useEffect(() => {
    void verify();
  }, []);

  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.audit', 'Audit Log') }]}
        title={t('audit.title', 'Audit Log')}
        subtitle={t('audit.subtitle', 'Every action is appended to this log. Each entry contains the SHA-256 of the previous one, so a removed or edited entry breaks the chain and is detected below. Entries cannot be changed or deleted from within HashVault.')}
        actions={<Button icon="shield" disabled={checking} onClick={() => void verify()}>{checking ? t('audit.checking', 'Checking…') : t('audit.verify', 'Verify chain')}</Button>} />
      {chain && (chain.valid ? (
        <Alert tone="success" icon="verified_user" title={t('audit.valid', 'Chain intact — {n} entries verified', { n: chain.entries })}>
          <span className="font-mono text-mono-sm break-all">{t('audit.head', 'Head hash:')} {group8(chain.head ?? '')}</span>
        </Alert>
      ) : (
        <Alert tone="error" icon="gpp_bad" title={t('audit.broken', 'Chain broken at entry #{id}', { id: chain.brokenAt ?? '?' })}>
          {chain.reason} {t('audit.brokenText', 'The first {n} entries are intact. The database may have been edited outside HashVault.', { n: chain.entries })}
        </Alert>
      ))}
      {error && <Alert tone="error" icon="error" title={t('audit.loadFailed', 'The audit log could not be read')}>{error}</Alert>}
      <section className={`${SURF} overflow-x-auto`} aria-label={t('audit.title', 'Audit Log')}>
        {data && data.entries.length === 0 ? (
          <EmptyState icon="history" text={t('audit.none', 'No entries yet.')} />
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}><tr>
              <th className={TH}>#</th>
              <th className={TH}>{t('audit.time', 'Time (UTC / local)')}</th>
              <th className={TH}>{t('audit.actor', 'Examiner')}</th>
              <th className={TH}>{t('audit.action', 'Action')}</th>
              <th className={TH}>{t('audit.details', 'Details')}</th>
              <th className={TH}>{t('audit.hash', 'Entry hash')}</th>
            </tr></thead>
            <tbody className={TBODY}>
              {data?.entries.map((e) => (
                <tr key={e.id} className="align-top">
                  <td className={`px-md py-sm font-mono text-mono-sm ${T2} tabular-nums`}>{e.id}</td>
                  <td className={`px-md py-sm font-mono text-mono-sm ${T1} whitespace-nowrap`}>{utcString(e.tsUtc)}<div className={T2}>{localTime(e.tsUtc)}</div></td>
                  <td className={`px-md py-sm font-label text-label-md ${T1}`}>{e.actor}</td>
                  <td className={`px-md py-sm font-mono text-mono-sm ${T1}`}>{e.action}</td>
                  <td className={`px-md py-sm font-body text-label-md ${T2} [overflow-wrap:anywhere] max-w-[420px]`}>{detailText(e.details)}</td>
                  <td className={`px-md py-sm font-mono text-mono-sm ${T2}`} title={e.hash}>{e.hash.slice(0, 16)}…</td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </section>
      {data && <Pager offset={offset} limit={PAGE} total={data.total} onChange={setOffset} />}
    </>
  );
}
