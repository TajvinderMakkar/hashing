// electron-builder custom signing hook (win.signtoolOptions.sign). Every file
// electron-builder signs (HashVault.exe, the uninstaller, the installer) goes
// through ../../tools/sign.ps1, the same script that signs the engine when it is
// staged, so one set of HV_SIGN_* variables configures everything and no
// certificate details live in this repository. Without them, sign.ps1 reports
// UNSIGNED and leaves the file unchanged.
const { execFileSync } = require('node:child_process');
const { join, sep } = require('node:path');

const script = join(__dirname, '..', '..', 'tools', 'sign.ps1');

module.exports = async function sign(configuration) {
  const file = configuration.path;
  // The engine was signed (or reported unsigned) when it was staged; its hashes are in
  // engine-manifest.json and must not change here.
  if (file.includes(`${sep}resources${sep}engine${sep}`)) return;
  execFileSync('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', script, '-Path', file], {
    stdio: 'inherit',
    windowsHide: true,
  });
};
