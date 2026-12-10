// electron-builder afterPack hook: flips Electron fuses in the packed
// HashVault.exe, before the installer is built (and before signing).
const { join } = require('node:path');
const { flipFuses, FuseVersion, FuseV1Options } = require('@electron/fuses');

module.exports = async function afterPack(context) {
  const exe = join(context.appOutDir, `${context.packager.appInfo.productFilename}.exe`);
  await flipFuses(exe, {
    version: FuseVersion.V1,
    resetAdHocDarwinSignature: false,
    // The binary cannot be used as a plain Node.js runtime.
    [FuseV1Options.RunAsNode]: false,
    // NODE_OPTIONS and --inspect cannot inject code or open a debugger.
    [FuseV1Options.EnableNodeOptionsEnvironmentVariable]: false,
    [FuseV1Options.EnableNodeCliInspectArguments]: false,
    // Only app.asar is loaded, and its hash must match the one embedded at build time.
    [FuseV1Options.OnlyLoadAppFromAsar]: true,
    [FuseV1Options.EnableEmbeddedAsarIntegrityValidation]: true,
    // Cookies and local storage are encrypted with the OS key store.
    [FuseV1Options.EnableCookieEncryption]: true,
    // file:// pages get no extra privileges; the app is served from its own hv:// scheme.
    [FuseV1Options.GrantFileProtocolExtraPrivileges]: false,
  });
  console.log(`  • fuses flipped in ${exe}`);
};
