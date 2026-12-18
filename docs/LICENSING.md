# HashVault Commercial Licensing Guide

HashVault uses **offline Ed25519 cryptographic licensing** strictly bound to each buyer's **system SSD serial** and **physical network adapter (MAC) set**, with **explicit time-period expiry** and **anti-clock-rollback protection**.

## How it works for commercial distribution

1. You build and ship the installer (`HashVault-Setup-<version>-x64.exe`). The installer embeds **only** your Ed25519 public key (`app/src/main/license/pubkey.ts`) and signed revocation list (`app/data/revocations.json`), plus the native C++ hardware module (`app/native/hv_hwid.node`).
2. Keep `tools/license/vendor-private.pem` **strictly secret** on your own machine (it is gitignored and never shipped).
3. When a buyer installs HashVault on their PC, the app opens on the **License Activation Required** screen and displays their unique **Machine ID** (`HV-XXXXX-XXXXX-XXXXX`) and **Activation Request Code (`HVREQ1:...`)**.
4. The buyer copies the request code (or saves a `.hvreq` file) and sends it to you.
5. You issue a signed `.lic` file bound to **their** PC and **time period** using `tools/license/issue.js`.
6. The buyer imports the `.lic` file (or pastes the token) in HashVault to unlock it offline.

## Security & hardware rules

- **System SSD check (`SSD_CHANGED`)**: Bound to the OS drive's hardware serial via Windows `IOCTL_STORAGE_QUERY_PROPERTY`. External USB/evidence drives can be plugged and unplugged freely, but replacing/cloning to another SSD or copying the license to another PC immediately locks the tool.
- **Physical MAC check (`MAC_CHANGED`)**: Bound to up to 3 physical Ethernet/Wi-Fi MAC addresses (virtual/VPN/randomized/Bluetooth adapters excluded). At least one licensed physical MAC must be present.
- **Time-period & clock guard (`EXPIRED` / `CLOCK_TAMPERED`)**: Every license specifies `issuedAt` and `expiresAt` (or `null` for perpetual). Rolling back the Windows system clock triggers `CLOCK_TAMPERED`.
- **Main-process + native enforcement**: All hashing, verification, image/video analysis, file tools, exports, and PDF report IPC calls are gated in the Electron main process, and hardware hashing + strict matching run in compiled C++ (`app/native/hv_hwid.node`).
- **Report traceability**: PDF, HTML, and CSV reports include the licensee name, `licenseId`, and validity date, and watermark the `licenseId` on reports.

## Vendor CLI commands (run from repo root)

### 1. Generate or rotate vendor signing keys

```powershell
# Initial setup (already generated; pass --force only if rotating keys)
node tools/license/keygen.js
```

> If you rotate keys with `--force`, back up the old `vendor-private.pem` first and rebuild the app (`npm run build` / `.\build.ps1`) so the new public key is embedded.

### 2. Issue a time-limited license for a buyer

```powershell
# 1-year (365 days) Pro license from a .hvreq file or HVREQ1:... string:
node tools/license/issue.js --req customer.hvreq --id HV-2026-0001 --customer "Acme Forensics Lab" --days 365 --out HV-2026-0001.lic

# Explicit expiry date:
node tools/license/issue.js --req "HVREQ1:..." --id HV-2026-0002 --customer "State Cyber Cell" --expires 2027-12-31 --out HV-2026-0002.lic

# 30-day evaluation license:
node tools/license/issue.js --req customer.hvreq --id HV-2026-0003 --customer "Trial User" --plan trial --days 30 --out HV-2026-0003.lic

# Perpetual (no expiry on that PC):
node tools/license/issue.js --req customer.hvreq --id HV-2026-0004 --customer "Enterprise Buyer" --perpetual --out HV-2026-0004.lic
```

### 3. Verify or inspect a `.lic` file

```powershell
node tools/license/verify.js HV-2026-0001.lic
```

### 4. Revoke a license

```powershell
node tools/license/revoke.js HV-2026-0001
```

Then rebuild (`npm run build` / `.\build.ps1`) to ship the updated signed `revocations.json` inside the next release.
