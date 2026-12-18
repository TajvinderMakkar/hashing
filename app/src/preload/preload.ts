// Sandboxed preload: exposes a small, fixed API on window.hashvault. No Node APIs leak.
import { contextBridge, ipcRenderer, webUtils } from 'electron';
import type { EngineEvent, EngineStatus, HashVaultBridge, LicenseStatusInfo } from '../shared/ipc';

// Channel names are duplicated here (not imported) so this bundle stays tiny and has no zod.
const CHANNEL_ENGINE = 'hv:engine';
const CHANNEL_NATIVE = 'hv:native';
const CHANNEL_EVENT = 'hv:event';
const CHANNEL_STATUS = 'hv:status';
const CHANNEL_LICENSE = 'hv:license';

const bridge: HashVaultBridge = {
  engine: (method, params) => ipcRenderer.invoke(CHANNEL_ENGINE, method, params ?? {}),
  native: (op, params) => ipcRenderer.invoke(CHANNEL_NATIVE, op, params ?? {}),
  pathForFile: (file) => webUtils.getPathForFile(file),
  onEngineEvent: (cb) => {
    const h = (_e: unknown, ev: EngineEvent) => cb(ev);
    ipcRenderer.on(CHANNEL_EVENT, h);
    return () => ipcRenderer.removeListener(CHANNEL_EVENT, h);
  },
  onEngineStatus: (cb) => {
    const h = (_e: unknown, s: EngineStatus) => cb(s);
    ipcRenderer.on(CHANNEL_STATUS, h);
    return () => ipcRenderer.removeListener(CHANNEL_STATUS, h);
  },
  onLicenseStatus: (cb) => {
    const h = (_e: unknown, l: LicenseStatusInfo) => cb(l);
    ipcRenderer.on(CHANNEL_LICENSE, h);
    return () => ipcRenderer.removeListener(CHANNEL_LICENSE, h);
  },
};

contextBridge.exposeInMainWorld('hashvault', bridge);
