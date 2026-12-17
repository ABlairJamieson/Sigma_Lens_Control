# Scripted camera capture

`capture_camera.py` requires only Python 3 (no SDK, NumPy, or Qt on the control PC).
The BeagleY must run both TCP services; the lens must be powered and in
`RegularMessaging`. Each BeagleY's ASI SDK index remains zero; `--slot` identifies
the GUI/gantry slot and selects its host mapping, rather than an SDK camera index.

Copy `cameras.example.json` to `cameras.json` and edit the host/ports to match your
installation. The example addresses are placeholders. `cameras.json` is git-ignored.
Alternatively pass `--host` and optional `--lens-port`/`--camera-port` directly.

From the repository root, capture one image to an exact filename:

```bash
python3 tools/capture_camera.py --slot 1 --host 192.168.50.2 \
  --focus-raw 9000 --aperture 2.8 --exposure-ms 20 --gain 50 \
  --output calibration/frame_001.tiff
```

Use `--aperture-raw 4864` instead of `--aperture 2.8` when exact protocol units are
needed. Focus is in the same raw units used by the GUI (8232..12777); aperture raw
units are 4352..6144. The script converts an f-number to raw units and confirms the
actual lens status before exposing. Focus tolerance defaults to two raw units and
can be changed with `--focus-tolerance`; aperture must match exactly. If the lens
cannot confirm the requested settings within `--settle-timeout`, no image is taken.
The script never automatically powers the lens or moves any gantry.

For a series using the configured slot mapping:

```bash
python3 tools/capture_camera.py --slot 1 \
  --focus-raw 9000 --aperture-raw 4864 --exposure-ms 20 --gain 50 \
  --count 10 --interval 1 --output 'calibration/frame_{index:04d}.tiff'
```

`--interval` is a delay after each completed capture, not a fixed trigger period.
Series filenames must contain `{index}` (optionally formatted) to avoid overwrites.
You may also use `{slot}` in the path. Existing TIFFs and sidecars are never replaced.
Only `.tif`/`.tiff` output is supported, preserving full-resolution unsigned RAW16.

Each image gets `<filename>.json`, e.g. `frame_001.tiff.json`, containing:

- Requested focus, aperture/f-number, exposure, gain, and focus tolerance.
- Reported lens settings and all available telemetry just before exposure, including
  firmware version (`unknown` for older firmware), camera ID, and sensor values.
- Actual camera response (dimensions, pixel format, exposure, gain, camera model,
  and capture start/end times when the updated bridge is installed).
- Slot/host/ports, sequence index, request/telemetry/save timestamps, and image path.

The telemetry snapshot is refreshed before every exposure rather than reusing a
buffered heartbeat from a previous capture. Missing sensors are not fabricated.
Metadata is also embedded in the TIFF ImageDescription. Incomplete transfers leave
no final TIFF or sidecar. Success prints one JSON object per image to stdout;
failures print JSON to stderr and exit nonzero. A failed series retains images
already completed. This makes the command usable from a gantry controller:

```python
import subprocess
subprocess.run([
    "python3", "tools/capture_camera.py", "--slot", "1",
    "--focus-raw", "9000", "--aperture", "2.8",
    "--exposure-ms", "20", "--gain", "50",
    "--output", "calibration/position_0001.tiff",
], check=True)
```

Avoid changing lens settings from another controller during a scripted acquisition.
The script requests/validates settings but does not implement a cross-client lens
reservation protocol. The ASI service serializes camera access and temporarily
pauses video for each full-resolution capture.

# Teensy maintenance and provisioning

See [TEENSY_UPDATE.md](TEENSY_UPDATE.md) for the shared CM5/BeagleY updater.
Both host provisioning paths require a separate Teensy camera ID; for example:

```sh
bash tools/provision_beagley.sh --board-number 2 --camera-id 7 --dry-run
```

The host number/IP and firmware camera ID need not match. Provisioning stages
published firmware source without uploading; use the dedicated updater to build
and explicitly flash the selected USB device.

## BeagleY provisioning, including PCH1

Run these commands from the repository checkout. PCH1 uses hostname `pch1` and
`192.168.50.2/24`; board N uses `192.168.50.(N+1)/24`. Supported board numbers are
1 through 253 (the broadcast address `.255` is never assigned). Camera ID is
independent of that address. Run provisioning as **photogrammetry**, not root:
it uses sudo for system configuration while keeping the venv and firmware staging
owned by photogrammetry. It does not upload Teensy firmware or reboot the board.

### 1. Share internet from the DAQ

On the DAQ, identify the internet uplink with `ip route` and the camera-switch
port with `ip -br address`. For our current DAQ, the internet uplink is `eno2np1`
and the camera switch is `eno1np0`, already assigned `192.168.50.1/24`:

```sh
sudo bash tools/share_camera_internet.sh --lan eno1np0 --uplink eno2np1
```

The script enables IPv4 forwarding and adds idempotent, subnet/interface-scoped
iptables NAT and forwarding rules. It never flushes existing firewall rules,
changes interface addresses, or changes the DAQ default route. The LAN must
already have an address on the specified subnet. `--dry-run` previews commands.
Rules and forwarding are **runtime settings**: rerun the command after a DAQ reboot.
The BeagleY's configured gateway is useful only while that DAQ is sharing internet.
Use the correct interface names on another DAQ; do not copy these names blindly.

### 2. Bootstrap an existing board that cannot yet reach GitHub

The network helper needs only Python's standard library. If the board's old
checkout lacks it, copy the **repository version** from the DAQ; no temporary
custom scripts are required. For PCH1, run on the DAQ:

```sh
ssh photogrammetry@192.168.50.2 'mkdir -p ~/sigma-bootstrap'
scp tools/configure_beagley_network.py photogrammetry@192.168.50.2:sigma-bootstrap/
ssh -t photogrammetry@192.168.50.2 \
  "sudo python3 /home/photogrammetry/sigma-bootstrap/configure_beagley_network.py --board-number 1 --gateway 192.168.50.1 --dns 10.51.1.21 --dns 10.51.1.20 --utc-epoch $(date +%s)"
```

Those DNS addresses are our current university DNS servers. Substitute the DNS
servers reachable through your own uplink (shown by `resolvectl dns` on the DAQ).
The DAQ clock must be correct: `--utc-epoch` copies its current Unix time, allowing
TLS/GitHub access even when the isolated board's clock has drifted. Clock setting
is optional; normal NTP can maintain it while internet is available. If installed,
`fake-hwclock` is saved too; it is approximate persistence, not a hardware RTC.
No TLS verification is disabled.

The helper sets the hostname and matching `/etc/hosts` entry, configures static
eth0, and stores optional gateway/DNS in
`/etc/systemd/network/10-eth0.network.d/90-daq-internet.conf`. It supports the
regular resolv.conf on our BeagleY image, systemd-resolved, and resolvconf-managed
symlinks. Unknown resolver symlinks are rejected rather than overwritten. Omitting
gateway/DNS on later runs retains previously configured settings. `usb0` is not
modified. Applying another board number changes the eth0 address and can disconnect
SSH; use the new address when reconnecting.

### 3. Preserve local work and update the checkout

On the BeagleY, inspect the checkout before updating:

```sh
cd ~/Sigma_Lens_Control
git status --short
git branch --show-current
```

For an existing installation with local changes, first make a backup outside the
checkout (including untracked files), then stash tracked edits:

```sh
mkdir -p ~/sigma-backups
tar -czf ~/sigma-backups/Sigma_Lens_Control-$(date -u +%Y%m%dT%H%M%SZ).tgz -C ~ Sigma_Lens_Control
git stash push -m "Before BeagleY reprovisioning"
git fetch origin
git switch main
git pull --ff-only origin main
```

Inspect untracked files or any failed Git command before continuing. Do not reset
or blindly reapply old bridge edits over the updated code. For a fresh installation,
clone the repository as photogrammetry into `~/Sigma_Lens_Control` instead.

### 4. Provision and restart bridges

On PCH1, from its updated checkout:

```sh
bash tools/provision_beagley.sh --board-number 1 --camera-id 1 \
  --gateway 192.168.50.1 --dns 10.51.1.21 --dns 10.51.1.20
```

Use `--dry-run` first to inspect the plan. On an installed board the existing ASI
SDK under `/opt/asi/ASI_linux_mac_SDK` is reused when the default staging directory
is absent. Alternatively specify `--sdk-source PATH`. A source already resolving
to the installed V1.41 directory is not copied onto itself. New installations
still need the vendor SDK staged as described by `--help`.

Provisioning applies network settings before apt/pip/Git downloads, installs the
bridge dependencies, prepares the latest published firmware source for the chosen
camera ID, enables both bridges, and restarts them. It never flashes a Teensy.
Existing replaced network/hosts/resolver/service files have a first-original
`.before-sigma-provision` backup next to them; retain the full checkout backup too.
The staged firmware release record is under `build/firmware/`. If the attached
Teensy already reports the promoted firmware version and intended ID, leave it
alone. Otherwise follow [TEENSY_UPDATE.md](TEENSY_UPDATE.md) and explicitly select
its USB serial for flashing.

After provisioning, check on the board:

```sh
hostname
ip route
git status --short
systemctl --no-pager --full status asi-bridge teensy-bridge
journalctl -u asi-bridge -u teensy-bridge -n 30 --no-pager
lsusb -t
```

Confirm `pch1`, address `.2`, active services, the intended Teensy ID/firmware,
and ASI detection. Check a still capture and live view from the DAQ GUI separately.
Provisioning does not guarantee USB3 negotiation or reset camera hardware.
If a configuration change must be undone, review and restore the corresponding
`.before-sigma-provision` backup, then reload/reconfigure networkd or reload/restart
systemd services as appropriate. The scripts do not automatically roll back a
partially completed installation.

## Offline PCH clock synchronization

On a successful TCP lens, camera or host connection, SigmaControl uses the
workstation's UTC time. Check the workstation clock before deployment.
A difference over one second steps the PCH system clock in either direction,
including on reconnect. Allow the clock verification message before recording.
This is for coarse timestamp alignment, not synchronized exposures.
The Power + Connection button retries the same operation. A failed SSH check
does not disconnect a camera. No internet or new listening port is required.

BeagleY and CM5 installers install the helper. For existing hosts, copy
tools/install_pch_clock.sh and tools/pch_clock.py into the same directory
on the PCH and run `sudo bash install_pch_clock.sh` there once.
From the DAQ, verify the host fingerprint and configure key login for each
address (e.g. `ssh-copy-id photogrammetry@192.168.50.4` if needed).
Check with `ssh -oBatchMode=yes photogrammetry@192.168.50.4 hostname`.
The name must match the slot, e.g. pch3. Keep private keys on the DAQ.

Only the installed root-owned helper can run passwordlessly under this rule.
It accepts no command arguments, reads one hostname and timestamp from stdin,
and changes only the system clock. Anyone with access to the photogrammetry
account can change that clock. To revoke, remove /etc/sudoers.d/99-sigma-pch-clock
and /usr/local/sbin/sigma-pch-clock as root.

## Component checks on connection

The frontend compares each PCH with the files included at frontend build time.
Refresh the workstation checkout and rebuild to pick up new references. No
Internet connection, sudo or new PCH software is required for the check.
The frontend uses the same trusted SSH key as clock sync and runs a read-only
Python probe. It checks the active systemd processes, hashes their Python
files, and looks for recent firmware telemetry from the running Teensy bridge.
Live lens telemetry takes precedence. If the journal is unavailable, connect
the lens and wait for a status frame.

An amber line under the connection buttons identifies differences or missing
information. A differing bridge may be older, newer, or locally modified.
Check the displayed file hash prefixes before replacing local edits. A restart
warning means files appear newer than the service process. The check covers
bridge code and firmware, not systemd permissions or installed hardware.
Reconnect to check again. No update is installed by the check.
