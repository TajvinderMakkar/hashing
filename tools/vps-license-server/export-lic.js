#!/usr/bin/env node
// Interactive + CLI .lic exporter for the HashVault VPS License Server.
// Lets the vendor export a hardware-bound signed .lic file to hand directly to a buyer.
const readline = require('node:readline/promises');
const { stdin, stdout } = require('node:process');
const { PLAN_FEATURES, exportLicenseFile } = require('./store');

function parseArgs(argv) {
  const flags = {};
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a.startsWith('--')) {
      const k = a.slice(2);
      const next = argv[i + 1];
      if (next !== undefined && !next.startsWith('--')) { flags[k] = next; i++; }
      else flags[k] = true;
    }
  }
  return flags;
}

async function main() {
  const flags = parseArgs(process.argv.slice(2));
  let target = flags.key || flags.id || null;
  let requestInput = flags.req || null;
  let customer = flags.customer || null;
  let plan = flags.plan || 'pro';
  let days = flags.days ?? 365;
  let expires = flags.expires || null;
  let perpetual = Boolean(flags.perpetual);
  let outPath = flags.out || null;

  if (!target && !requestInput) {
    const rl = readline.createInterface({ input: stdin, output: stdout });
    try {
      console.log('Export HashVault .lic File:');
      console.log('  1) From buyer Machine Activation Request (HVREQ1:... or .hvreq file)');
      console.log('  2) From an existing License Key / License ID (HVK-... or HV-...)');
      const mode = (await rl.question('Choose [1/2] (default 1): ')).trim() || '1';
      if (mode === '2') {
        target = (await rl.question('Enter existing License Key or License ID: ')).trim();
        const optReq = (await rl.question('Optional buyer HVREQ1/.hvreq path (press Enter if already bound): ')).trim();
        if (optReq) requestInput = optReq;
      } else {
        requestInput = (await rl.question('Paste buyer HVREQ1:... code or .hvreq file path: ')).trim();
        customer = (await rl.question('Customer / Buyer Name: ')).trim();
        console.log(`Available plans: ${Object.keys(PLAN_FEATURES).join(', ')}`);
        plan = (await rl.question('Plan [pro]: ')).trim().toLowerCase() || 'pro';
        const period = (await rl.question('Time period (days e.g. 30 / 365, date YYYY-MM-DD, or "perpetual") [365]: ')).trim() || '365';
        if (period.toLowerCase() === 'perpetual') perpetual = true;
        else if (/^\d{4}-\d{2}-\d{2}/.test(period)) expires = period;
        else days = Number(period);
      }
      const customOut = (await rl.question('Output .lic path (Enter for default exports/<id>.lic): ')).trim();
      if (customOut) outPath = customOut;
    } finally {
      rl.close();
    }
  }

  const res = exportLicenseFile({
    target,
    requestInput,
    customer,
    plan,
    days,
    expires,
    perpetual,
    licenseId: flags['license-id'] || null,
    outPath,
  });

  const p = res.meta;
  console.log('\nExported encrypted & signed .lic file:');
  console.log(`  File        : ${res.filePath}`);
  console.log(`  License Key : ${res.key}`);
  console.log(`  License ID  : ${p.licenseId}`);
  console.log(`  Customer    : ${p.customer}`);
  console.log(`  Plan        : ${p.plan}`);
  console.log(`  Features    : ${p.features.join(', ')}`);
  console.log(`  Expires At  : ${p.expiresAt || 'Perpetual'}`);
  console.log('\nDownload to your Windows PC with:');
  console.log(`  scp taj@191.215.51.171:${res.filePath} .`);
}

main().catch((err) => {
  console.error('Error:', err.message);
  process.exit(1);
});
