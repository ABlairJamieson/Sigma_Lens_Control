#!/usr/bin/env bash
# Run on the DAQ. Add only scoped forwarding rules; never flush the firewall.
set -Eeuo pipefail
LAN='' UPLINK='' SUBNET='192.168.50.0/24' DRY_RUN=0
usage() {
  echo 'Usage: sudo bash tools/share_camera_internet.sh --lan eno1np0 --uplink eno2np1 [--subnet 192.168.50.0/24] [--dry-run]'
  echo 'Uses the existing LAN address. Rules last until reboot; rerun after DAQ reboot.'
}
while (($#)); do
  case "$1" in
    --lan|--uplink|--subnet) [[ $# -ge 2 ]] || { usage; exit 1; }; case "$1" in --lan) LAN="$2";; --uplink) UPLINK="$2";; --subnet) SUBNET="$2";; esac; shift 2;;
    --dry-run) DRY_RUN=1; shift;;
    -h|--help) usage; exit 0;;
    *) usage; exit 1;;
  esac
done
[[ "$LAN" =~ ^[a-zA-Z0-9_.:-]+$ && "$UPLINK" =~ ^[a-zA-Z0-9_.:-]+$ && "$LAN" != "$UPLINK" ]] || { echo 'Specify distinct LAN/uplink interfaces' >&2; exit 1; }
python3 - "$SUBNET" <<'PY'
import ipaddress,sys
ipaddress.IPv4Network(sys.argv[1])
PY
run() { if ((DRY_RUN)); then printf '+ %q' "$1"; shift; printf ' %q' "$@"; printf '\n'; else "$@"; fi; }
if ((!DRY_RUN)); then
  ((EUID == 0)) || { echo 'Run with sudo' >&2; exit 1; }
  command -v iptables >/dev/null
  ip link show dev "$LAN" >/dev/null
  ip link show dev "$UPLINK" >/dev/null
  ip -j -4 address show dev "$LAN" | python3 -c 'import ipaddress,json,sys; net=ipaddress.ip_network(sys.argv[1]); assert any(ipaddress.ip_address(a["local"]) in net for d in json.load(sys.stdin) for a in d["addr_info"]), "LAN needs an existing address on the camera subnet"' "$SUBNET"
fi
run sysctl -w net.ipv4.ip_forward=1
rule() {
  local table="$1" chain="$2"; shift 2
  if ((DRY_RUN)); then
    run iptables -t "$table" -I "$chain" 1 "$@"
  elif ! iptables -t "$table" -C "$chain" "$@" 2>/dev/null; then
    iptables -t "$table" -I "$chain" 1 "$@"
  fi
}
rule nat POSTROUTING -s "$SUBNET" -o "$UPLINK" -m comment --comment sigma-camera-internet -j MASQUERADE
rule filter FORWARD -i "$LAN" -o "$UPLINK" -s "$SUBNET" -m comment --comment sigma-camera-internet -j ACCEPT
rule filter FORWARD -i "$UPLINK" -o "$LAN" -d "$SUBNET" -m conntrack --ctstate ESTABLISHED,RELATED -m comment --comment sigma-camera-internet -j ACCEPT
printf 'Internet sharing configured from %s through %s (until reboot).\n' "$LAN" "$UPLINK"
