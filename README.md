# Sigma_Lens_Control

For the **Radxa CM5 custom carrier**, use the separate terminal checklist
[cm5_setup/readme.txt](cm5_setup/readme.txt), installer
[cm5_setup/install.py](cm5_setup/install.py), and NetworkManager helper
[cm5_setup/network.sh](cm5_setup/network.sh). The BeagleY instructions below
and `tools/provision_beagley.sh` are a different setup; do not apply them to CM5.

Control software for the Sigma 15mm Art lens (Sony E-mount protocol) and ASI 6200 camera.

---

## Overview

The system consists of:

- Backend firmware running on a Teensy 4.0  
- Frontend Qt GUI for setting focus and aperture, and taking picutres with the ASI 6200.
- Frontend has eight tabs for connecting up to eight cameras at different static IP addresses.
- (Optional) TCP bridge running on a Beagle board for network-based control  

---

## Architecture

### Direct USB Mode (Bench Mode)

```
Qt GUI → USB Serial → Teensy → Lens
```

- No network required  
- Recommended for development  

---

### TCP Bridge Mode (Deployment Mode)

```
Qt GUI → TCP → Beagley → USB → Teensy → Lens
```

- Enables remote/headless operation  
- Used for DAQ deployment  

---

# Beagley Setup (TCP Bridge Mode)

## Network Topology

```
DAQ Computer  ←→  Switch  ←→  Beagley  ←→  USB → Teensy + Camera
```

Example IP scheme:

- DAQ: `192.168.50.1`  
- Beagley #1: `192.168.50.2`  
- Beagley #2: `192.168.50.3`  

---

## 1. Provision a BeagleY automatically

The repository includes an idempotent provisioning script:

```bash
chmod +x tools/provision_beagley.sh
sudo tools/provision_beagley.sh --board-number 2
```

Use `--board-number 2` through `--board-number 7` for the six additional
boards. The script assigns hostname `pchN` and `eth0` address
`192.168.50.(N+1)/24`. It installs the Debian dependencies, creates the
`.venv`, installs `zwoasi`, installs the ASI udev rule, configures both
systemd bridges, and validates the result. It does not modify `usb0`.

Run a preview first with:

```bash
tools/provision_beagley.sh --board-number 2 --dry-run
```

### ASI SDK staging

For now, keep the downloaded SDK on the provisioning PC at:

```text
C:\Users\ablai\Downloads\ASI_Camera_SDK-linux\ASI_Camera_SDK
```

The extracted staging directory must contain
`ASI_linux_mac_SDK/lib/armv8/libASICamera2.so` and
`ASI_linux_mac_SDK/lib/asi.rules`. Copy that directory to the BeagleY at
`/home/photogrammetry/Downloads/ASI_Camera_SDK-linux`, or pass its actual
path with `--sdk-source`. You may also pass the `ASI_linux_mac_SDK`
directory itself. The script installs it at
`/opt/asi/ASI_linux_mac_SDK` and retains the versioned directory
`/opt/asi/ASI_linux_mac_SDK_V1.41`.

The script assumes the repository is at
`/home/photogrammetry/Sigma_Lens_Control` on each BeagleY. If that path
differs, adjust the `WorkingDirectory` and `ExecStart` paths in the service
templates before provisioning.

### Camera FPGA heatsink TMP117 telemetry

The provisioning script installs `python3-smbus` and adds `photogrammetry` to
the `i2c` and `gpio` groups so the bridge can read the optional TMP117 sensor
on the BeagleY header. The service also declares these supplementary groups
explicitly. The expected wiring is physical pins 1 (3.3 V), 3 (SDA), 5 (SCL),
and 9 (GND); the current sensor assembly uses address `0x48` on I2C
bus 1. The ASI bridge reports the value as
`camera_fpga_heatsink_temperature_c` in its normal `status` diagnostics
response, and the GUI displays/logs it alongside the camera diagnostics.
Boards without a sensor remain supported; their
diagnostics report the read error without stopping the bridge.

For a manual hardware check:

```bash
sudo i2cdetect -y -r 1 0x48 0x48
```

## 2. Configure Beagley Ethernet manually

Create:

```bash
sudo nano /etc/network/interfaces.d/eth0
```

Add:

```ini
auto eth0
allow-hotplug eth0
iface eth0 inet static
    address 192.168.50.2
    netmask 255.255.255.0
```

---

## 2. Configure DAQ Network

```bash
sudo ip addr add 192.168.50.1/24 dev <interface>
sudo ip link set <interface> up
```

---

## 3. Verify Devices

```bash
lsusb
ls /dev/ttyACM*
```

---

## 4. Auto-Start Services

### Teensy Bridge

Create:

```bash
sudo nano /etc/systemd/system/teensy-bridge.service
```

```ini
[Unit]
Description=Teensy TCP Bridge
After=network.target

[Service]
ExecStart=/usr/bin/python3 /home/photogrammetry/Sigma_Lens_Control/teensy_bridge/teensy_bridge.py
WorkingDirectory=/home/photogrammetry/Sigma_Lens_Control/teensy_bridge
Restart=always
User=photogrammetry

[Install]
WantedBy=multi-user.target
```

Enable:

```bash
sudo systemctl daemon-reload
sudo systemctl enable teensy-bridge
sudo systemctl start teensy-bridge
```

---

### ASI Camera Bridge

Create:

```bash
sudo nano /etc/systemd/system/asi-bridge.service
```

```ini
[Unit]
Description=ASI Camera TCP Bridge
After=network.target

[Service]
ExecStart=/usr/bin/python3 /home/photogrammetry/Sigma_Lens_Control/asi_bridge/asi_bridge.py
WorkingDirectory=/home/photogrammetry/Sigma_Lens_Control/asi_bridge
Restart=always
User=photogrammetry

[Install]
WantedBy=multi-user.target
```

Enable:

```bash
sudo systemctl daemon-reload
sudo systemctl enable asi-bridge
sudo systemctl start asi-bridge
```

---

## 5. Verify Services

```bash
systemctl status teensy-bridge
systemctl status asi-bridge
ss -tlnp | grep 500
```

Expected ports:

- `5000` → Lens (Teensy bridge)  
- `5001` → Camera  

---

## 6. Connect GUI

Lens:

```
tcp:192.168.50.2:5000
```

Camera:

```
tcp:192.168.50.2:5001
```

---

## 7. Troubleshooting

### Network

```bash
ping 192.168.50.2
```

### Logs

```bash
journalctl -u teensy-bridge -f
journalctl -u asi-bridge -f
```

---

## Notes

- Static IPs are required (no DHCP assumed)  
- USB networking (`192.168.7.x`) is only used for initial setup  
- Services auto-restart on failure  

---

## Result

Power on Beagley → system is ready in ~10 seconds.

## Temperature and humidity history

The **Environment history** tab plots BME280 temperature (°C) and relative humidity (%)
for all eight device slots. Connect each slot's lens/Teensy bridge to receive readings;
the ASI camera connection alone does not supply BME280 telemetry. Logging continues
while another tab is selected, for as long as the GUI and bridge connections are open.

Choose `1week`, `3days`, `1day`, `12h`, `6h`, `3h`, `1h`, or `10min`.
Colors identify slots. Temperature scales automatically; humidity uses 0–100%.
The time axis follows the current time. Gaps longer than 30 seconds are not joined.

The **Motion history** tab shows X/Y/Z plots for magnetic field (µT), gyroscope
(rad/s), or acceleration (m/s²), with the same eight time ranges and slot colors.
Both views keep one representative heartbeat every ten seconds in memory. The CSV
retains **every received sensor/status heartbeat**, normally every two seconds,
regardless of the selected tab or the device's UI refresh setting. Missing or invalid
measurements are blank; valid measurements from the other sensors are still saved.
The GUI requests status automatically when a connected bridge is quiet for five seconds.
Firmware heartbeat output is independent of debug verbosity in the updated firmware;
the GUI's status requests also support the older firmware. Firmware changes require
building and flashing the Teensy separately.

Logs include timestamp with timezone, slot, actual connected endpoint, firmware camera
ID, temperature, humidity, pressure, magnetic X/Y/Z, gyro X/Y/Z, acceleration X/Y/Z,
and heading. The tab displays the log directory and reports write/archive failures.
On Linux it is normally `~/.local/share/SigmaControl/environment/`.

A new `week_YYYY-MM-DD.csv` file starts each Monday at local midnight. Completed weeks
are compressed in the background to `.csv.gz`, with lossless verification before the
original CSV is removed. Maintenance runs on startup and every minute, including
when no bridge is connected. Archives are retained indefinitely. Previous daily CSV
logs remain readable and are also compressed once their week is complete. The most
recent week of history loads automatically from both plain and gzip files on startup.
To extract any archived week for analysis, use `gzip -dk week_YYYY-MM-DD.csv.gz`.
If an archive conflicts with its CSV or compression fails, both are preserved and
an error is reported. Sensor logging requires the GUI to remain running and the
lens/Teensy bridges to be connected.

Build with Qt Widgets, Concurrent, Network, and SerialPort (Qt 5.15 or Qt 6), zlib
development headers/library, qmake, and a C++17 compiler:

```bash
mkdir -p frontend/build
cd frontend/build
qmake ../SigmaControl.pro
make -j4
./SigmaControl
```

Run the environment history tests (using simulated bridges; no hardware required):

```bash
mkdir -p frontend/build/tests
cd frontend/build/tests
qmake ../../tests/environment_history_test.pro
make -j4
QT_QPA_PLATFORM=offscreen ./environment_history_test
```

## Firmware v1, live preview, and automation

Firmware `2.0.0` reports its version in status telemetry and is preserved on
`firmware/v2`; `firmware/v1` retains the initial release. V2 restores the connected
camera's sensor/logic rail startup and protects queued lens replies during handshake. See [firmware version policy](backend/README.md) before future backend
changes. Local camera IDs remain deployment-specific.

Above the preview, **Live view** enables streaming from the selected camera slot.
Turning it off keeps the latest live frame; a subsequent still capture replaces it.
Changing camera slots restores that slot's latest preview. The **Fullscreen** button
displays live or frozen imagery fitted to the screen;
press **Esc** to return. Fullscreen requests a screen-sized stream, capped at 4K.
Live view follows changes to the slot's exposure/gain while running, or can use
separate live settings (preview exposure is capped at 2 seconds). Still captures
retain the requested full exposure and RAW16 resolution. Autofocus detail uses a
small unbinned crop at the selected focus ROI; the new Autofocus button performs a bounded
contrast search using fresh frames and actual lens-position feedback.
See [live view, autofocus and hardware-test notes](frontend/LIVE_VIEW.md).
Capturing through the GUI pauses and then resumes live view automatically.
Choose the autofocus scoring size (1024×768, 100×100, or 50×50 sensor pixels),
then click an image to place the focus ROI; right-click to centre it. Image clicks no longer open an external viewer or fullscreen. The
Fullscreen button still enlarges the preview and also supports ROI selection.

Focus and aperture also accept direct **raw numeric entry**. Select **Decimal**
or **Hexadecimal (0x)** under Lens controls, type the desired raw value, then
click **Set focus** or **Set aperture**. Changing the format retains the same
number; typing does not send lens commands. The fields follow sliders and actual
lens-position updates, and are disabled during autofocus. Aperture raw values
are not f-numbers; the nearby label still shows the converted f-number.
Focus runs **Near on the left → Far on the right**: the slider, arrow keys, and
Near/Far step buttons follow that direction. Lower raw focus numbers mean farther
focus for the supported lens. The existing raw command ranges are unchanged.

Update/restart `asi-bridge` on each BeagleY before enabling live view; older bridges
continue to support still capture but will reject the new live command. The versioned
firmware also requires a separate Teensy build/upload. See [bridge deployment and API](asi_bridge/README.md).

For gantry/calibration automation, [the Python capture tool](tools/README.md) takes
slot, focus, aperture, exposure, gain, and an exact output filename. It also supports
numbered series, confirms lens settings, and saves a JSON metadata/telemetry sidecar
next to every TIFF. The GUI's still captures now also save JSON sidecars.

Hardware-free validation:

```bash
python3 -m unittest discover -s tests -v
# Requires NumPy, OpenCV, Pillow, and g++ for the fake camera, file validation, and firmware parser tests.
# Build/run frontend/tests/environment_history_test.pro as documented above;
# it also checks live video decoding, freezing, fullscreen, capture/resume, and sidecars.
```

### CM5 carrier v1.1 camera power and telemetry

The optional v1.1 carrier service owns camera 12 V enable and reads two INA226
monitors plus one J602 TMP117 at 0x48. Provision with
`sudo python3 cm5_setup/install.py --sdk PATH_TO_SDK --camera-id ID --carrier-v1-1`.
Camera 12 V defaults OFF after boot. SigmaControl provides per-camera power
buttons and voltage/current/temperature readbacks on Power + Connection. Its independent
**Connect host** connection uses the existing port 5001 and works with the ASI
camera disconnected or off. No extra port or Teensy firmware change is needed.
See [carrier setup and protocol](cm5_setup/CARRIER_CONTROL.md).

On the DAQ desktop, launch the frontend with `frontend/run_sigma_control.sh`
(or `./run_sigma_control.sh` from `frontend`). The launcher clears inherited
Qt library/plugin search overrides for this process, avoiding conflicts with
older Qt libraries bundled with WaveDump. It does not change WaveDump or shell
startup configuration. Build `frontend/SigmaControl` with qmake/make first.

### Updating Teensy firmware on CM5 or BeagleY

Use the shared [Teensy updater](tools/TEENSY_UPDATE.md). Host provisioning now
requires an explicit `--camera-id ID` and stages the latest published release,
without flashing. `tools/install_teensy_tools.sh` installs native Linux tools;
`python3 tools/update_teensy.py --camera-id ID` builds without connected hardware.
Upload is a separate explicit `--flash --serial USB_SERIAL` operation, followed
by ID/version verification. Released firmware is selected by the published,
commit-pinned `tools/firmware-release.json`, never an arbitrary working tree.
