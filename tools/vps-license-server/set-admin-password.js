#!/usr/bin/env node
// Sets or resets the HashVault Admin Web Portal password on the VPS.
const readline = require('node:readline/promises');
const { stdin, stdout } = require('node:process');
const { setAdminPassword } = require('./auth');

async function main() {
  let pass = process.argv[2];
  if (!pass) {
    const rl = readline.createInterface({ input: stdin, output: stdout });
    try {
      pass = (await rl.question('New Admin Web Portal password (min 6 chars): ')).trim();
    } finally {
      rl.close();
    }
  }
  setAdminPassword(pass);
  console.log('Admin Web Portal password updated (all previous browser sessions logged out).');
}

main().catch((err) => {
  console.error('Error:', err.message);
  process.exit(1);
});
