#!/bin/bash
# Run once as root on the camera host, including existing installations.
set -euo pipefail
[[ $EUID == 0 ]] || { echo 'Run with sudo on the PCH.' >&2; exit 1; }
id photogrammetry >/dev/null
src="$(dirname "$(realpath "$0")")/pch_clock.py"
dest=/usr/local/sbin/sigma-pch-clock
install -d -o root -g root -m 0755 /usr/local/sbin
rule=$(mktemp /etc/sudoers.d/.sigma-clock.XXXXXX)
trap 'rm -f "$rule"' EXIT
printf 'photogrammetry ALL=(root) NOPASSWD: %s ""\n' "$dest" > "$rule"
chmod 0440 "$rule"
/usr/sbin/visudo -cf "$rule"
install -o root -g root -m 0755 "$src" "$dest"
mv -f "$rule" /etc/sudoers.d/99-sigma-pch-clock
echo 'Clock helper installed. Verify workstation SSH key access before deployment.'
