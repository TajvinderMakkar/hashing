// electron-builder configuration: one NSIS x64 installer for every Windows
// machine, with or without an NVIDIA GPU. Run through ../build.ps1, which
// first stages the engine and the licence notices into ../build/stage.
const { join } = require('node:path');
const { existsSync } = require('node:fs');

const stage = join(__dirname, '..', 'build', 'stage');
if (!existsSync(join(stage, 'engine', 'hashvault_engine.exe'))) {
  throw new Error('The engine is not staged. Run build.ps1 (or tools/stage_engine.ps1) first.');
}

/** @type {import('electron-builder').Configuration} */
module.exports = {
  appId: 'app.hashvault.desktop',
  productName: 'HashVault',
  copyright: 'Copyright © 2026 HashVault',
  directories: { output: 'release', buildResources: 'build-resources' },

  // Only the built app; sources, tests and dev dependencies stay out.
  files: ['out/**/*', 'package.json'],
  asar: true,
  npmRebuild: false,
  nodeGypRebuild: false,
  // Chromium UI strings for the app's two languages only.
  electronLanguages: ['en-US', 'hi'],

  extraResources: [
    { from: join(stage, 'engine'), to: 'engine' },
    { from: join(stage, 'licenses'), to: 'licenses' },
    { from: join(stage, 'engine-manifest.json'), to: 'engine-manifest.json' },
  ],

  // Hardens the Electron binary after packing (see scripts/after-pack.cjs).
  afterPack: join(__dirname, 'scripts', 'after-pack.cjs'),

  win: {
    target: [{ target: 'nsis', arch: ['x64'] }],
    icon: 'build-resources/icon.ico',
    executableName: 'HashVault',
    requestedExecutionLevel: 'asInvoker',
    // Code signing: not configured. Unsigned installers trigger SmartScreen warnings.
    // To sign with a certificate in the Windows store, set:
    //   signtoolOptions: { certificateSubjectName: 'Your Company Ltd', rfc3161TimeStampServer: 'http://timestamp.digicert.com' },
    // To sign with Azure Trusted Signing, set instead (and AZURE_CLIENT_ID/SECRET/TENANT_ID in the environment):
    //   azureSignOptions: { publisherName: 'Your Company Ltd', endpoint: 'https://eus.codesigning.azure.net',
    //                       certificateProfileName: '<profile>', codeSigningAccountName: '<account>' },
    // The engine EXE/DLLs under resources/engine are signed too when signing is configured
    // (signExts below), so Windows shows one publisher for every binary.
    signExts: ['.exe', '.dll'],
  },

  nsis: {
    oneClick: false,
    perMachine: false,             // installs for the current user; no administrator rights needed
    allowElevation: true,          // ...unless the user picks a folder like Program Files
    allowToChangeInstallationDirectory: true,
    createDesktopShortcut: true,
    createStartMenuShortcut: true,
    shortcutName: 'HashVault',
    installerIcon: 'build-resources/icon.ico',
    uninstallerIcon: 'build-resources/icon.ico',
    uninstallDisplayName: 'HashVault',
    // Cases, results and the audit log are evidence: uninstalling never deletes them.
    deleteAppDataOnUninstall: false,
    artifactName: 'HashVault-Setup-${version}-x64.${ext}',
  },

  // Automatic updates are off: HashVault makes no network connections.
  // To enable them later, add electron-updater to the app and set, for example:
  //   publish: { provider: 'generic', url: 'https://updates.example.com/hashvault/' },
  publish: null,
};
