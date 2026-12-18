# HashVault VPS License Server (Cloudflare Tunnel Edition)

Zero-dependency Node.js license server bound strictly to `127.0.0.1:4000` (internal port only — no firewall ports exposed) and exposed securely over HTTPS via **Cloudflare Tunnel (`cloudflared`)**.

## Deployed Services on `taj@191.215.51.171`

- `hashvault-license.service` (`~/.config/systemd/user/hashvault-license.service`): runs `server.js` on `127.0.0.1:4000`.
- `hashvault-tunnel.service` (`~/.config/systemd/user/hashvault-tunnel.service`): runs `cloudflared tunnel --url http://127.0.0.1:4000`.
- Current Tunnel URL: `https://outlined-incidents-jackie-ferry.trycloudflare.com` (embedded in [vps.ts](../../app/src/main/license/vps.ts)).

> **Production Note on Quick Tunnel vs Named Tunnel**:
> Quick Tunnels (`*.trycloudflare.com`) generate a new URL if `hashvault-tunnel.service` restarts or the VPS reboots. For a permanent, unchanging URL across reboots, create a free Cloudflare Zero Trust Named Tunnel with your own domain and replace `ExecStart` in `~/.config/systemd/user/hashvault-tunnel.service` with:
> `ExecStart=%h/.local/bin/cloudflared tunnel --no-autoupdate run --token <YOUR_CLOUDFLARE_TUNNEL_TOKEN>`
> Then update `DEFAULT_LICENSE_SERVER` in `app/src/main/license/vps.ts` and rebuild the installer.

## Commands on VPS (`ssh taj@191.215.51.171`)

```bash
hv-new                             # Interactive: asks Customer, Plan, Time Period -> outputs HVK-... key
hv-keys                            # Lists all keys, status, expiry, and bound machines
hv-revoke HVK-XXXX-XXXX-XXXX-XXXX  # Revoke a key immediately
hv-logs                            # Live server logs
```
