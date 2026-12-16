// Identity of a report or export made from a HashVault job: its ID, and the entry that lets
// "Trace report" recognise the saved file later.
import { makeReportID, getMACAddress } from './filetools/system_info';
import { remember, uniqueID } from './filetools/report';
import type { EngineHost } from './engine-host';

export interface Stamp { id: string; mac: string; createdAt: string }

export async function newReport(registry: string): Promise<Stamp> {
  const when = new Date();
  const mac: string = await getMACAddress();
  return { id: await uniqueID(makeReportID(mac, when), registry), mac, createdAt: when.toISOString() };
}

export async function registerReport(engine: EngineHost, jobId: number, stamp: Stamp, target: string, registry: string): Promise<void> {
  const job = await engine.call<{ filesTotal: number; params: { algorithms?: string[] } }>('job.get', { jobId });
  await remember({ ...stamp, fileCount: job.filesTotal, algorithms: job.params.algorithms ?? [], contentHash: null }, target, registry);
}
