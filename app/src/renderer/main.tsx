import { StrictMode, useEffect } from 'react';
import { createRoot } from 'react-dom/client';
import './styles.css';
import { Shell } from './components/Shell';
import { ActivationGate } from './components/ActivationGate';
import { EmptyState } from './components/ui';
import { useT } from './i18n';
import { useRoute } from './router';
import { AuditLog } from './screens/AuditLog';
import { BatchJobs } from './screens/BatchJobs';
import { Cases } from './screens/Cases';
import { Dashboard } from './screens/Dashboard';
import { ImageAnalysis } from './screens/ImageAnalysis';
import { VideoAnalysis } from './screens/VideoAnalysis';
import { JobView, LatestResults } from './screens/JobView';
import { Libraries } from './screens/Libraries';
import { NewJob } from './screens/NewJob';
import { Reports } from './screens/Reports';
import { Settings } from './screens/Settings';
import { Verify } from './screens/Verify';
import { FileTools } from './screens/FileTools';
import { startAppStore, useApp } from './store/app';

function Screen() {
  const route = useRoute();
  const t = useT();
  const engineReady = useApp((s) => s.engineInfo != null);
  useEffect(() => {
    document.getElementById('main-content')?.scrollTo(0, 0);
  }, [route.name, route.param]);
  if (!engineReady) return <EmptyState icon="hourglass_top" text={t('app.waiting', 'Waiting for the hashing engine…')} />;
  switch (route.name) {
    case 'dashboard':
      return <Dashboard />;
    case 'new':
      return <NewJob />;
    case 'job': {
      const id = Number(route.param);
      return Number.isInteger(id) && id > 0 ? <JobView key={id} id={id} exportFormat={route.query.get('export') ?? undefined} /> : <LatestResults />;
    }
    case 'results':
      return <LatestResults />;
    case 'verify':
      return <Verify tab={route.query.get('tab') ?? undefined} path={route.query.get('path') ?? undefined} />;
    case 'batch':
      return <BatchJobs filter={route.query.get('filter') ?? undefined} />;
    case 'cases':
      return <Cases />;
    case 'reports':
      return <Reports />;
    case 'libraries':
      return <Libraries />;
    case 'images': {
      const j = Number(route.query.get('job'));
      const jobId = Number.isInteger(j) && j > 0 ? j : undefined;
      return <ImageAnalysis key={jobId ?? 0} jobId={jobId} />;
    }
    case 'videos': {
      const j = Number(route.query.get('job'));
      const jobId = Number.isInteger(j) && j > 0 ? j : undefined;
      return <VideoAnalysis key={jobId ?? 0} jobId={jobId} />;
    }
    case 'tools':
      return <FileTools />;
    case 'audit':
      return <AuditLog />;
    case 'settings':
      return <Settings />;
    default:
      return <EmptyState icon="explore_off" text={t('app.notFound', 'This page does not exist.')} />;
  }
}

function App() {
  const route = useRoute();
  const t = useT();
  const license = useApp((s) => s.license);
  if (!license) {
    return (
      <div className="h-full flex items-center justify-center">
        <EmptyState icon="verified_user" text={t('app.checkingLicense', 'Checking license…')} />
      </div>
    );
  }
  if (!license.ok) {
    return <ActivationGate status={license} />;
  }
  return (
    <Shell route={route.name}>
      <Screen />
    </Shell>
  );
}

startAppStore();
createRoot(document.getElementById('root')!).render(
  <StrictMode>
    <App />
  </StrictMode>,
);
