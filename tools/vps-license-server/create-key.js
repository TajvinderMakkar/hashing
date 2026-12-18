#!/usr/bin/env node
// Interactive + CLI license key generator for the HashVault VPS License Server.
// Prompts for customer name, plan, time period, and optionally exports a hardware-bound .lic file.
const readline = require('node:readline/promises');
const { stdin, stdout } = require('node:process');
const { PLAN_FEATURES, createKey, exportLicenseFile } = require('./store');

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
  const interactive = !flags.customer;
  let customer = flags.customer;
  let email = flags.email || '';
  let organization = flags.org || flags.organization || '';
  let plan = flags.plan;
  let startDate = flags.start || null;
  let days = flags.days;
  let expires = flags.expires;
  let perpetual = Boolean(flags.perpetual);
  let licenseId = flags.id || null;
  let reqInput = flags.req || null;
  let outPath = flags.out || null;

  const rl = interactive ? readline.createInterface({ input: stdin, output: stdout }) : null;
  try {
    if (interactive) {
      customer = (await rl.question('Customer / Buyer Name: ')).trim();
      email = (await rl.question('Email (optional): ')).trim();
      organization = (await rl.question('Organization (optional): ')).trim();
      console.log(`Available plans: ${Object.keys(PLAN_FEATURES).join(' | ')}`);
      plan = (await rl.question('Plan [pro]: ')).trim().toLowerCase() || 'pro';
      const st = (await rl.question('Start Date YYYY-MM-DD (Enter for immediate/activation time): ')).trim();
      if (st) startDate = st;
      const period = (await rl.question('Time period (days e.g. 10 / 30 / 365, date YYYY-MM-DD, or "perpetual") [365]: ')).trim() || '365';
      if (period.toLowerCase() === 'perpetual') {
        perpetual = true;
      } else if (/^\d{4}-\d{2}-\d{2}/.test(period)) {
        expires = period;
      } else {
        days = Number(period);
      }
      const customId = (await rl.question('License ID (Enter for auto): ')).trim();
      if (customId) licenseId = customId;
    }

    const rec = createKey({
      customer,
      email,
      organization,
      plan: plan || 'pro',
      startDate,
      days: days ?? 365,
      expires: expires || null,
      perpetual,
      licenseId,
      maxMajor: flags['max-major'] !== undefined ? Number(flags['max-major']) : null,
    });

    console.log('\nCreated HashVault License Key:');
    console.log(`  License Key : ${rec.key}`);
    console.log(`  License ID  : ${rec.licenseId}`);
    console.log(`  Customer    : ${rec.customer}${rec.organization ? ` (${rec.organization})` : ''}${rec.email ? ` <${rec.email}>` : ''}`);
    console.log(`  Plan        : ${rec.plan}`);
    console.log(`  Features    : ${rec.features.join(', ')}`);
    console.log(`  Start Date  : ${rec.startDate || 'On activation'}`);
    console.log(`  Time Period : ${rec.perpetual ? 'Perpetual (no expiry)' : rec.fixedExpiresAt ? `Until ${rec.fixedExpiresAt}` : `${rec.validityDays} days (starts on first activation)`}`);

    if (interactive && !reqInput) {
      const wantExport = (await rl.question('\nDo you want to export a .lic file right now? [y/N]: ')).trim().toLowerCase();
      if (wantExport === 'y' || wantExport === 'yes') {
        console.log('Note: A .lic file is bound to a specific PC (SSD + MAC).');
        const enteredReq = (await rl.question('Paste buyer HVREQ1:... code or .hvreq path (or Enter to skip and export later via hv-export): ')).trim();
        if (enteredReq) {
          reqInput = enteredReq;
          const customOut = (await rl.question(`Output .lic path (Enter for exports/${rec.licenseId}.lic): `)).trim();
          if (customOut) outPath = customOut;
        } else {
          console.log(`Skipped .lic export for now. Give the buyer License Key "${rec.key}" to activate online, or run "hv-export --key ${rec.key} --req <HVREQ1>" later.`);
        }
      }
    }

    if (reqInput) {
      const exp = exportLicenseFile({ target: rec.key, requestInput: reqInput, outPath });
      console.log('\nExported encrypted & signed .lic file:');
      console.log(`  File        : ${exp.filePath}`);
      console.log(`  Expires At  : ${exp.meta.expiresAt || 'Perpetual'}`);
      console.log(`  Download    : scp taj@191.215.51.171:${exp.filePath} .`);
    } else if (!interactive) {
      console.log('\nShare ONLY the License Key above with the buyer (or pass --req <HVREQ1> to also export a .lic file).');
    }
  } finally {
    rl?.close();
  }
}

main().catch((err) => {
  console.error('Error:', err.message);
  process.exit(1);
});
