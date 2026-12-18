#!/usr/bin/env bash
# Printed automatically on interactive SSH login to show HashVault license status and all issued keys.
export PATH="$HOME/.local/bin:$PATH"
HV_DIR="$HOME/hashvault-license-server"

TUNNEL_URL=""
if [ -f "$HV_DIR/data/cloudflared.log" ]; then
  TUNNEL_URL=$(grep -oE 'https://[a-zA-Z0-9-]+\.trycloudflare\.com' "$HV_DIR/data/cloudflared.log" 2>/dev/null | tail -n 1 || true)
fi
if [ -z "$TUNNEL_URL" ] && [ -f "$HV_DIR/data/tunnel_url.txt" ]; then
  TUNNEL_URL=$(cat "$HV_DIR/data/tunnel_url.txt" 2>/dev/null || true)
fi

echo ""
echo "========================================================================"
echo "  HashVault License Server Dashboard  (Internal 127.0.0.1:4000)"
echo "========================================================================"
if command -v systemctl >/dev/null 2>&1; then
  SVC_STATE=$(systemctl --user is-active hashvault-license 2>/dev/null || echo "unknown")
  TUN_STATE=$(systemctl --user is-active hashvault-tunnel 2>/dev/null || echo "unknown")
  echo "  License Server : $SVC_STATE (127.0.0.1:4000)"
  echo "  CF Tunnel      : $TUN_STATE"
fi
if [ -n "$TUNNEL_URL" ]; then
  echo "  Tunnel URL     : $TUNNEL_URL"
  echo "  Web Portal     : $TUNNEL_URL/admin"
fi
if [ -f "$HV_DIR/list-keys.js" ] && command -v node >/dev/null 2>&1; then
  echo ""
  HV_VPS_DATA_DIR="$HV_DIR/data" node "$HV_DIR/list-keys.js"
fi
echo ""
echo "  Commands:"
echo "    hv-new       -> Create a new License Key (asks customer, plan, time period)"
echo "    hv-export    -> Export a signed .lic file to give directly to buyer"
echo "    hv-keys      -> Refresh this License Keys table"
echo "    hv-revoke    -> Revoke a key: hv-revoke HVK-XXXX-XXXX-XXXX-XXXX"
echo "    hv-passwd    -> Change Web Portal admin password"
echo "    hv-logs      -> View live server logs"
echo "========================================================================"
echo ""
