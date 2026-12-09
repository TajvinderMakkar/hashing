// Settings → Compute: CPU details, NVIDIA GPU status and selection, CPU-only switch, and the
// GPU self-test (CPU/GPU parity, speed, calibration; report saved in the data folder).
import { useCallback, useEffect, useState, type ReactNode } from 'react';
import { call, errorMessage, native, onEngineEvent } from '../api/client';
import type { ComputeStatus, EngineInfo, SelftestReport } from '../api/types';
import { locale, useT } from '../i18n';
import { formatBytes, formatNumber } from '../lib/format';
import { useApp } from '../store/app';
import { Alert, Badge, Button, Card, Field, INPUT, T1, T2, TBODY, TH, THEAD } from './ui';

function Row({ label, children }: { label: string; children: ReactNode }) {
  return (
    <div className="grid grid-cols-1 sm:grid-cols-[220px_1fr] gap-xs sm:gap-md py-xs">
      <dt className={`font-label text-label-md ${T2}`}>{label}</dt>
      <dd className={`font-body text-body-md ${T1} break-words`}>{children}</dd>
    </div>
  );
}

export function ComputeCard({ info }: { info: EngineInfo | null }) {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const toast = useApp((s) => s.toast);
  const [st, setSt] = useState<ComputeStatus | null>(null);
  const [busy, setBusy] = useState(false);
  const [step, setStep] = useState('');
  const [report, setReport] = useState<SelftestReport | null>(null);

  const load = useCallback(() => {
    call<ComputeStatus>('compute.status').then(setSt).catch(() => setSt(null));
  }, []);
  useEffect(() => {
    load();
    return onEngineEvent((e) => {
      if (e.method === 'compute.changed') setSt(e.params as ComputeStatus);
      else if (e.method === 'compute.selftestProgress') setStep((e.params as { step: string }).step);
    });
  }, [load]);

  const setMode = async (mode: 'auto' | 'cpu') => {
    try {
      setSt(await call<ComputeStatus>('compute.setMode', { mode }));
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const useDevice = async (index: number) => {
    try {
      const r = await call<{ ok: boolean; reason: string; status: ComputeStatus }>('compute.selectDevice', { index });
      setSt(r.status);
      if (!r.ok) toast('error', r.reason);
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  const runSelftest = async () => {
    setBusy(true);
    setReport(null);
    setStep('');
    try {
      const r = await call<SelftestReport>('compute.selftest');
      setReport(r);
      setSt(r.status);
    } catch (e) {
      toast('error', errorMessage(e));
    } finally {
      setBusy(false);
      setStep('');
    }
  };

  const ms = (v: number | null) => (v === null ? t('compute.failed', 'failed') : `${formatNumber(Math.round(v * 10) / 10, loc)} ms`);
  const gpuLine = st?.active ? (
    <Badge tone="success" icon="memory">{st.device}</Badge>
  ) : (
    <span>{st?.reason || info?.gpu.reason || '—'}</span>
  );

  return (
    <Card label={t('settings.compute', 'Compute')}>
      <h2 className={`font-title text-title-lg ${T1}`}>{t('settings.compute', 'Compute')}</h2>
      <dl>
        <Row label={t('settings.cpu', 'Processor')}>{info ? `${info.cpu.brand} · ${t('settings.threads', '{n} threads', { n: info.cpu.threads })}` : '—'}</Row>
        <Row label={t('settings.simd', 'Acceleration')}>
          {info ? <span className="inline-flex flex-wrap gap-xs"><Badge tone="neutral">{info.cpu.simd}</Badge>{info.cpu.shaNi && <Badge tone="success" icon="bolt">{t('settings.shaNi', 'SHA extensions')}</Badge>}</span> : '—'}
        </Row>
        <Row label={t('settings.gpu', 'GPU')}>{gpuLine}</Row>
        {st && st.loaded && <Row label={t('compute.driver', 'NVIDIA driver')}>{st.driverVersion === 'none' ? t('compute.noDriver', 'Not installed') : t('compute.driverCuda', 'Installed (supports CUDA {v})', { v: st.driverVersion })}</Row>}
        {st && <Row label={t('compute.component', 'GPU component')}>{st.loaded ? st.build : st.reason}</Row>}
        {st && (
          <Row label={t('compute.videoDecode', 'Video hardware decoding')}>
            {st.videoDecoders?.length ? st.videoDecoders.join(', ') : t('compute.none', 'None (software decoding)')}
          </Row>
        )}
        {st && st.active && (
          <Row label={t('compute.session', 'This session')}>
            {t('compute.counters', '{ops} GPU operations · {fb} redone on the CPU', { ops: formatNumber(st.counters.gpuOperations, loc), fb: formatNumber(st.counters.cpuFallbacks, loc) })}
          </Row>
        )}
      </dl>

      {st && (st.devices?.length ?? 0) > 0 && (
        <div className="overflow-x-auto">
          <table className="w-full text-left">
            <thead className={THEAD}>
              <tr>
                <th className={TH}>{t('compute.device', 'GPU')}</th>
                <th className={TH}>{t('compute.cc', 'Compute capability')}</th>
                <th className={TH}>{t('compute.memory', 'Memory')}</th>
                <th className={TH}>{t('compute.state', 'State')}</th>
              </tr>
            </thead>
            <tbody className={TBODY}>
              {st.devices.map((d) => (
                <tr key={d.index}>
                  <td className={`px-md py-sm font-body text-body-md ${T1}`}>{d.name}</td>
                  <td className={`px-md py-sm font-body text-body-md ${T1}`}>{d.computeCapability}</td>
                  <td className={`px-md py-sm font-body text-body-md ${T1}`}>{formatBytes(d.memoryBytes, loc)}</td>
                  <td className="px-md py-sm">
                    {d.active ? (
                      <Badge tone="success" icon="check_circle">{t('compute.inUse', 'In use')}</Badge>
                    ) : d.usable ? (
                      <Button size="md" onClick={() => void useDevice(d.index)} disabled={st.mode === 'cpu'}>{t('compute.useThis', 'Use this GPU')}</Button>
                    ) : (
                      <span className={`font-body text-label-md ${T2}`}>{d.reason}</span>
                    )}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}

      {st?.loaded && (
        <Field label={t('compute.mode', 'Use the GPU')} htmlFor="st-compute-mode">
          <select id="st-compute-mode" className={INPUT} value={st.mode} onChange={(e) => void setMode(e.target.value as 'auto' | 'cpu')}>
            <option value="auto">{t('compute.auto', 'Automatically, when it is faster')}</option>
            <option value="cpu">{t('compute.cpuOnly', 'Never (CPU only)')}</option>
          </select>
        </Field>
      )}

      <p className={`font-body text-label-md ${T2}`}>
        {t('compute.hint', 'File hashes (SHA-256 and the others) always run on the CPU, which is faster for them. An NVIDIA GPU, when present, speeds up similarity searches over large collections and video decoding. Results are identical whichever device computes them: the GPU must match the CPU in a check before it is used.')}
      </p>

      <div className="flex flex-wrap items-center gap-sm">
        <Button icon="science" onClick={() => void runSelftest()} disabled={busy}>{busy ? t('compute.testing', 'Testing…') : t('compute.selftest', 'Run GPU self-test')}</Button>
        {busy && step && <span className={`font-body text-label-md ${T2}`} role="status">{step}</span>}
      </div>

      {report && (
        <div className="flex flex-col gap-sm" data-testid="selftest-report">
          <Alert
            tone={!report.gpuTested ? 'info' : report.passed ? 'success' : 'error'}
            icon={!report.gpuTested ? 'info' : report.passed ? 'check_circle' : 'error'}
            title={!report.gpuTested ? t('compute.notTested', 'No GPU to test') : report.passed ? t('compute.passed', 'All GPU checks passed') : t('compute.failedTitle', 'GPU checks failed')}
            action={report.reportFile ? <Button icon="folder_open" onClick={() => void native('shell.showItem', { path: report.reportFile })}>{t('compute.showReport', 'Show report file')}</Button> : undefined}
          >
            {report.summary}
          </Alert>
          {report.checks.length > 0 && (
            <ul className="flex flex-col gap-xs">
              {report.checks.map((c) => (
                <li key={c.name} className={`font-body text-body-md ${T1} flex gap-sm items-start`}>
                  <Badge tone={c.passed ? 'success' : 'error'}>{c.passed ? t('compute.pass', 'Pass') : t('compute.fail', 'Fail')}</Badge>
                  <span>{c.name}: <span className={T2}>{c.detail}</span></span>
                </li>
              ))}
            </ul>
          )}
          {report.timings.length > 0 && (
            <div className="overflow-x-auto">
              <table className="w-full text-left">
                <thead className={THEAD}>
                  <tr>
                    <th className={TH}>{t('compute.op', 'Operation')}</th>
                    <th className={TH}>{t('compute.size', 'Size')}</th>
                    <th className={TH}>CPU</th>
                    <th className={TH}>GPU</th>
                  </tr>
                </thead>
                <tbody className={TBODY}>
                  {report.timings.map((x) => (
                    <tr key={`${x.operation}-${x.size}`}>
                      <td className={`px-md py-sm font-body text-body-md ${T1}`}>{x.operation === 'pairs' ? t('compute.opPairs', 'Similarity search (all pairs)') : t('compute.opTiles', 'Perceptual hashes')}</td>
                      <td className={`px-md py-sm font-body text-body-md ${T1} tabular-nums`}>{formatNumber(x.size, loc)}</td>
                      <td className={`px-md py-sm font-body text-body-md ${T1} tabular-nums`}>{ms(x.cpuMs)}</td>
                      <td className={`px-md py-sm font-body text-body-md ${T1} tabular-nums`}>{ms(x.gpuMs)}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </div>
      )}
    </Card>
  );
}
