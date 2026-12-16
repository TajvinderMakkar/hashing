// This PC's identity (MAC address, no user names), readable sizes and report IDs
const os = require('os');
const { execFile } = require('child_process');

// Sizes of up to 4 digits stay in bytes, anything longer becomes KB / MB / GB / TB
function formatFileSize(bytes) {
  if (bytes < 10000) return `${bytes} bytes`;
  let value = bytes / 1024;
  let unit = 0;
  while (value >= 1024 && unit < 3) { value /= 1024; unit++; }
  return `${value.toFixed(2)} ${['KB', 'MB', 'GB', 'TB'][unit]}`;
}

const cleanMAC = mac => String(mac || '').replace(/[^0-9a-f]/gi, '').toUpperCase();
const displayMAC = mac => cleanMAC(mac).match(/../g)?.join(':') || 'Not available';
const VIRTUAL = /virtual|vethernet|vmware|hyper-v|loopback|bluetooth|tap|vpn|wsl/i;

// os.networkInterfaces() only lists connected adapters, so it is the fallback
function fromInterfaces() {
  const list = Object.entries(os.networkInterfaces())
    .filter(([name]) => !VIRTUAL.test(name))
    .flatMap(([, addresses]) => addresses)
    .filter(a => !a.internal && cleanMAC(a.mac) !== '000000000000');
  return list.map(a => cleanMAC(a.mac)).sort()[0] || '';
}

// The physical network card, also when it is disconnected, so the ID stays the same offline
let macPromise;
function getMACAddress() {
  macPromise = macPromise || new Promise(resolve => {
    if (process.platform !== 'win32') return resolve(fromInterfaces());
    const command = "Get-NetAdapter -Physical | ForEach-Object { $_.MacAddress + '|' + $_.PhysicalMediaType + '|' + $_.InterfaceDescription }";
    execFile('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', command],
      { windowsHide: true, timeout: 20000 }, (err, stdout) => {
        const adapters = String(stdout || '').split('\n').map(line => line.trim().split('|'))
          .filter(([mac, , description]) => cleanMAC(mac).length === 12 && !VIRTUAL.test(description || ''));
        // wired first, then Wi-Fi
        const rank = ([, media]) => /802\.3/.test(media) ? 0 : /802\.11/i.test(media) ? 1 : 2;
        adapters.sort((a, b) => rank(a) - rank(b) || cleanMAC(a[0]).localeCompare(cleanMAC(b[0])));
        resolve(adapters.length ? cleanMAC(adapters[0][0]) : fromInterfaces());
      });
  });
  return macPromise;
}

const two = n => String(n).padStart(2, '0');

// HashVault - year (2 digits) - month (4 bit binary) - first 8 of MAC - day, hour, minute, second
function makeReportID(mac, when = new Date()) {
  return ['HashVault', two(when.getFullYear() % 100), (when.getMonth() + 1).toString(2).padStart(4, '0'),
    (cleanMAC(mac) || '00000000').slice(0, 8),
    two(when.getDate()) + two(when.getHours()) + two(when.getMinutes()) + two(when.getSeconds())].join('-');
}

// What an ID says on its own, without the report list
function decodeReportID(text) {
  const m = String(text).match(/HashVault-(\d{2})-([01]{4})-([0-9A-F]{8})-(\d{2})(\d{2})(\d{2})(\d{2})(?:-\d{1,4}(?!\d))?/);
  if (!m) return null;
  const month = parseInt(m[2], 2);
  if (month < 1 || month > 12) return null;
  return { id: m[0], date: `${m[4]}-${two(month)}-20${m[1]}`, time: `${m[5]}:${m[6]}:${m[7]}`, macStart: m[3].match(/../g).join(':') };
}

module.exports = { formatFileSize, getMACAddress, displayMAC, makeReportID, decodeReportID };
