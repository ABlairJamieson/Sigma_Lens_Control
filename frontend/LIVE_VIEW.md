# Live view, focus and independent housing power

These frontend and ASI bridge changes require no Teensy firmware change. They use
existing SF (set focus) and ST (status) commands. Live settings, USB speed, focus crops and housing readbacks have been checked
on pch5. Completed autofocus accuracy still needs calibration against the real
lens/scene; automated tests use simulated cameras/lenses.

## Live exposure and response time

Live view normally follows the selected slot's capture exposure and gain, including
changes made while it is running. Uncheck **Use capture exposure/gain** to set a
separate live exposure/gain without changing still-capture settings. Live exposure
is limited to 0.001–2000 ms; longer capture exposures are left unchanged and the live
status identifies the 2 s limit. SDK-confirmed live exposure/gain appear in status.
A frame already exposing or queued in the SDK may still use the previous settings.

The frontend now requests the next frame as soon as the preceding frame has been
decoded/displayed; it no longer adds a 200 ms delay (which previously imposed a
maximum below 5 fps). It keeps only one request in flight. The bridge applies live
exposure/gain changes without restarting video, and avoids repeating unchanged
SDK control transactions. The displayed fps measures delivered frame intervals. Hover over live status for
SDK frame-read time, image processing/JPEG time, request round trip and payload
size; these help separate camera/host work from network/display costs.

Full view acquires unbinned RAW8 and averages pixels when reducing the image for
display, preserving brightness relative to unbinned captures without binning gain.
Full-field sensor transfer is larger and frame rate may be lower. Fullscreen can request a larger image
and therefore more processing/transfer. Focus detail and autofocus read the
selected unbinned sensor ROI, up to 1024×768 pixels. The smaller region reduces
transfer size and retains fine detail for scoring.

USB 3 only speeds the camera-to-host part of the path. Sensor readout/exposure,
SDK buffering, image conversion/JPEG, the network and GUI display also contribute.
Use the frame rate readout to compare full view, autofocus detail and fullscreen, and verify the actual negotiated USB speed on the
host when testing (e.g. `lsusb -t`), rather than inferring it from image size.

## Selecting the focus region

Click inside the displayed image to move the selected **sensor-pixel** scoring box.
Choose **AF: 100 × 100 px** or **AF: 50 × 50 px** for a small distant target,
or keep **AF: 1024 × 768 px** for the original wide-region behavior.
The yellow box marks the selected region; its screen size changes with the preview
scale, but its sensor size stays fixed. At sensor edges it is clamped and aligned
to the SDK's 8-pixel X / 2-pixel Y grid. Smaller sensors use the largest fitting ROI.
The sharpness readout follows this region in both views, using its central 80%.
Compare scores within one view mode/scale. Autofocus
always uses the unbinned crop.

Right-click inside the image to centre the ROI. Each camera slot retains its own
selection for this application session. Black margins around the image are ignored.
Selection works on full live view, frozen/still previews, and the explicit Fullscreen
view. Clicks in an already cropped view map through that crop to full-sensor
coordinates, allowing small location adjustments. Selection is locked during AF.

Single and double clicks no longer open an external image viewer or enlarge the
preview. Use the **Fullscreen** button to enlarge and Esc to return. Before a live
frame has supplied sensor geometry, a crosshair marks the intended location; start
live view to obtain the accurate fixed-size box. Autofocus requires the updated
host bridge to confirm the selected sensor crop before moving the lens.

## Autofocus

Click a stationary, textured part of the subject in the full preview to place the
focus ROI over it, then set a useful live
exposure/gain, and manually get reasonably close to focus. Connect the lens and
camera, ensure lens status is **RegularMessaging**, and click **Autofocus**.
The **± raw** value limits the search around the current focus (default ±256,
clipped to the existing supported lens range 8232–12777). Increase it if necessary;
a narrow local search cannot guarantee a global focus solution.

The GUI first verifies a fresh focus-capable frame from the host bridge before
sending any focus movement. It selects focus detail and freezes
exposure/gain/aperture/manual lens controls. The search:

- measures nine coarse positions, then up to nine fine positions around the best;
- approaches every position, including the final one, from the same direction,
  using a 32-unit backoff where the lens limits permit it;
- polls ST every 250 ms and waits for reported actual focus to match the request;
- waits another 350 ms, changes a unique frame token and restarts the small ROI
  video stream, discarding two startup frames before scoring;
- takes the median of three scores at each position, and returns to the best
  measured position with a final telemetry check;
- scores three fresh frames after returning and verifies that their median is at
  least 90% of the winning search score. A lower score flags the result for manual
  inspection at the chosen position.

The score is mean squared Sobel gradient magnitude (Tenengrad) after a light 3×3
Gaussian blur, measured in the central 80% of the selected ROI before
resizing/JPEG. This is contrast-detection autofocus. See the
[OpenCV comparison of focus measures](https://opencv.org/blog/autofocus-using-opencv-a-comparative-study-of-focus-measures-for-sharpness-assessment/)
and [Pertuz et al., Analysis of focus measure operators (2013)](https://isp-utb.github.io/seminario/papers/Pattern_Recognition_Pertuz_2013.pdf).
Coarse-to-fine search, the bounds, timing and backlash allowance are this project's
initial implementation choices; they need tuning against the real lens/housing.

Dark/saturated frames, missing position/frame feedback, insufficient score
variation or a three-minute search timeout cancel the search. **Cancel** requests
the original position and waits for telemetry before releasing the controls.
Closing the window during autofocus also cancels/returns before closing. If the
lens is disconnected or does not acknowledge, the result explicitly says the
position could not be verified. A peak at the search edge is flagged for manual
checking or a wider search. This is a first implementation, not yet calibrated for
moving subjects, changing illumination, underwater backscatter or low texture.

## Power + Connection without an ASI connection

On a PCH's **Power + Connection** tab, click **Connect host**. It uses the host
and camera port configured on that same page (normally 5001), but opens
an independent TCP connection and sends `carrier_read`, not ASI `status`/open.
No additional network port is needed. The connected host endpoint is displayed.

Camera 12 V switching and INA226/TMP117 readbacks work when the ASI camera is off,
unplugged, or disconnected in the frontend. Disconnecting the camera leaves host
telemetry connected. **Disconnect host** closes only housing control/telemetry.
Changing the host/port disconnects housing control so old readings cannot be used
for a newly selected host. BeagleY hosts and missing services remain unsupported.

Readbacks continue on their own five-second polling connection during capture/live
view; they are marked stale if replies cease. Power changes are disabled during
capture/live view/autofocus, and the bridge also rejects conflicting power commands.
Stop live view before power-off. The computer's 5 V rail remains monitoring only.

## Deployment and validation

Update **both** the desktop frontend and each host's `asi_bridge/asi_bridge.py`.
After updating the host checkout used by its service:

```sh
sudo systemctl restart asi-bridge
```

Do not restart sigma-carrier merely to deploy these changes: restarting that
service defaults camera power OFF. Rebuild the desktop frontend with qmake/make
(or use the prepared x86_64 executable) and launch through
`frontend/run_sigma_control.sh` to avoid the WaveDump Qt library conflict.
An older bridge can still supply its older live view, but autofocus refuses to move
until the new focus frame fields are present.

Hardware-free checks:

```sh
python3 -m unittest discover -s tests -v
# Build/run these .pro files in separate build directories:
# frontend/tests/live_view_test.pro       (QT_QPA_PLATFORM=offscreen)
# frontend/tests/autofocus_test.pro
# frontend/tests/carrier_control_test.pro (QT_QPA_PLATFORM=offscreen)
# frontend/tests/environment_history_test.pro (QT_QPA_PLATFORM=offscreen)
```

When hardware returns: first confirm host-only power/readbacks with the camera
connection closed; then compare live gain/exposure changes and frame rates, test
focus detail, and finally run a small autofocus search on a stationary focus chart.
Confirm the selected position against manual focus, repeat from both approach
directions and check cancellation. Repeat cold starts through the single surface
switch separately to assess USB 3 negotiation; live-view changes do not validate
that hardware power-sequencing fix.

## PCH connections and lens recovery

The eight device pages are PCH1–PCH8, with defaults 192.168.50.2–192.168.50.9
respectively (lens TCP 5000, camera/host TCP 5001). Addresses start disabled; check
**Edit** beside the address to allow a temporary override. Every startup restores
the assigned PCH address and clears Edit, ignoring old saved address overrides.
Port edits remain saved separately under `pch1` … `pch8` in SigmaControl settings.

Each PCH has three pages: **Camera + Lens**, **Power + Connection**, and
**Environment**. In Power + Connection, click **Connect host**, enable camera
12 V, then connect camera/lens. Host power and telemetry do not require an ASI
camera connection. Existing Connect both/Disconnect both shortcuts remain above
the pages.

A failed TCP lens connection, or no Teensy ID/state within 3 seconds, requests
one `lens_bridge_restart` through that PCH's camera/host bridge. SigmaControl
waits 6 seconds for the service and retries once; no second restart occurs in
that attempt. Missing USB or a failed retry produces an explicit failure.
Disconnect cancels pending recovery. Serial-direct connections are unaffected.
The host camera bridge must be updated for this command. The fixed service must
run as the same user with `Restart=always`; no sudo permission is added. Restart
requests are rate-limited to one per 30 seconds. Only the Teensy bridge restarts;
this does not restart sigma-carrier or change camera 12 V.


Autofocus completion now explicitly reports the lens-confirmed final raw position.
Cancel returns to the starting focus, rather than applying the best partial-search
sample. The session log records the scores and lens, settling, and frame timings. A return timeout reports uncertainty
and the last reported position, without claiming the original focus was restored.
An autofocus result remains visible if subsequent live frames time out.


## Preview zoom

Roll the mouse wheel over the preview to zoom in/out at the cursor (1× to 128×).
Middle-drag pans; **Fit** returns to the entire image. This works in the main and
fullscreen viewer, and each PCH retains its own zoom/pan while the app is open.
Zoom is display-only: it enlarges the received preview, without changing capture
settings, camera acquisition, the autofocus score, or the sensor-pixel focus ROI.
Clicking moves the selected sensor-pixel scoring ROI through the displayed zoomed
coordinates; its outline scales with zoom. Right-click still centres the ROI.

Select **Focus detail** to display the unbinned crop, initially at native pixel scale.
Use fullscreen if the preview pane clips the crop. Autofocus leaves detail mode
on so you can inspect the result. Uncheck it to return to the full-field preview.
Zoom and focus selection are locked while autofocus is active.

**Use capture exposure/gain** is checked on startup. Duplicate live exposure/gain
inputs are hidden while linked and appear only when that option is unchecked.
The existing 2-second live-exposure cap still applies; still exposure is unchanged.


## Timeout recovery and measured limitations

The host allows six seconds plus twice the exposure for a steady full-field video
read (eight seconds during startup); focus crops retain a three-second allowance.
The full-field setting accounts for a measured 3.87-second SDK read that exceeded
the former three-second deadline. Discarded startup frames share one request
budget so they cannot each consume a separate long wait.

After three consecutive SDK timeouts, the bridge stops/restarts the preview stream
once without changing camera power. It retains ownership during recovery and
continues reporting live-active so power cannot be switched in the restart gap.
Focus samples discard two startup frames again. A good frame resets the recovery
budget; three more timeouts without a good frame stop preview with an explicit
error. The frontend keeps Live view checked while retrying and shows the recovery
state; persistent or other hard errors still turn it off.

pch5 hardware tests on 2026-11-20 confirmed that 1024 MB USB buffering and hardware
binning did not eliminate long full-field stalls. Hardware binning produced fast
bursts (roughly 53–127 ms SDK reads), but a longer run still stalled, so it is not
enabled by default. A 4096×3072 sensor crop was faster in the short benchmark but
reduces field of view. JPEG resizing and display zoom do not reduce sensor-readout
work. These changes improve recovery; they do not establish a fix for the remaining
host/SDK/USB transport stalls. Comparison results are saved with this chat's outputs.

## Inspecting full-resolution captures

With Live view off, the viewer uses the selected PCH's last saved 16-bit TIFF,
loaded in the background at its original spatial resolution. Wheel zoom,
middle-drag pan, Fit, and Fullscreen operate on those full-resolution pixels.
The display maps 16-bit values to 8-bit brightness, matching the PNG preview;
the TIFF's original pixel values remain unchanged. The reduced PNG is only a
fallback while loading or if the TIFF is unavailable. Stopping live view restores
the last capture. Only the active PCH's decoded TIFF is cached to limit memory;
last-capture paths are saved per PCH and restored on startup if the TIFF still exists.

Building the frontend and its tests now also requires libtiff development files
(`libtiff-dev` on Debian/Ubuntu); the viewer uses libtiff directly and does not
require Qt's optional TIFF image plugin.


### Small distant targets: exact 50×50 / 100×100 pixel autofocus

The AF size selector measures **original, unbinned camera pixels**, independent of
preview-window size or manual zoom. For a small distant feature:

1. Choose **AF: 100 × 100 px** or **AF: 50 × 50 px**.
2. Zoom into the full image and click the target. Enable **Focus detail**
   and click again in that detail view to refine its position at pixel scale.
3. Check the yellow box encloses the desired feature, then run autofocus. The
   selected size and position are locked during the search and final verification.

The camera still reads an aligned context crop up to 1024×768 pixels. Keeping
this context makes placement possible without enlarging or interpolating the
small target. The **small yellow box is the scored region**, not the entire
context image. Its exact 50×50 or 100×100 pixels are used for exposure checks and
uncompressed sharpness scoring; unlike the legacy wide-region metric, there is
no hidden 10% border inset. Gradients use only this patch, so surrounding features
cannot contribute. Boxes clamp at sensor edges without rounding their size to
camera ROI alignment. Selections are remembered per slot during the GUI session.

The full-field preview is resized for display: use focus detail to judge individual
sensor pixels. Autofocus always acquires unbinned detail frames. Small boxes need
adequate target texture and exposure; an empty/flat/dark/saturated patch can still
fail the existing contrast checks. A narrower box isolates a target but does not
create spatial detail absent from the optical image.

Update **both** the frontend and the host's `asi_bridge/asi_bridge.py`, then
restart `asi-bridge` on the host. A bridge that ignores the small-region request
is rejected during preflight before lens motion. This feature requires no Teensy
firmware changes. The original wide choice remains the default.


### Magnifying live focus detail

Enable **Focus detail**, then scroll up over the live image to enlarge individual
unbinned preview pixels (up to 128×); scroll down to zoom out. Enlargement uses
nearest-neighbor rendering, so a camera pixel becomes a visible block rather
than being smoothed. The zoom readout shows `1:1` or e.g. `14.6× pixels`.
A 100×100 scoring area can therefore occupy hundreds of screen pixels.
Middle-drag pans the detail crop. **Fit** resets detail to 1:1. Fullscreen uses
the same detail zoom, and each PCH retains its own display zoom during the session.
Full-field/still-image zoom remains separate and now also supports up to 128×.

This is local display zoom: it does not resize the AF scoring box, change its
sensor coordinates, request a new sensor readout mode, or change the focus score.
Wheel zoom also works while autofocus runs; target selection remains locked.
The view cannot show sensor detail outside the context crop being delivered.

### Averaged fine autofocus for stationary targets

After normal autofocus, click **Fine AF (average)** to refine the current position.
It selects the 50×50 sensor-pixel box at the current target and measures the
starting position first, then every integer focus position within ±8 raw units.
The usual 32-unit backlash approach is retained, so lens motion can extend beyond
that measured range. All movement stays within the existing supported lens limits.

Each measurement averages **eight consecutive uncompressed RAW8 patches in
floating point before calculating sharpness**. It does not average JPEGs or
merely average eight sharpness scores. Each position uses the median of three
independent averaged measurements (24 scored raw frames), after the existing
settling delay, token change and two discarded startup frames. Partial averages
are discarded on timeout; they never span lens positions or requests. Clipping
checks retain the worst saturation fraction among the eight source patches.
The displayed 50×50 patch is averaged too; the surrounding context is not.

A best search score less than 1% above the averaged starting score keeps the
starting position. Otherwise the selected position is reapproached and measured
again. Its final score must be at least 95% of its search score and at least 99%
of the starting score; failed verification returns to the starting position and
requires lens acknowledgement before reporting restoration. The percentages are
conservative heuristics, not statistical confidence intervals. Actual improvement
is not guaranteed by noise averaging or by a higher metric alone.

The fine pass retains the three-minute total limit and supports Cancel. At long
exposures or with repeated USB stalls it may time out and restore the start.
It is intended for **stationary targets**, with exposure/gain/aperture unchanged
throughout the pass. It cannot undo optical blur or subpixel motion. Its averaged
scores should be compared with other averaged scores, not directly with the
previous single-frame normal-AF result. Both GUI and camera bridge need this
update; preflight rejects bridges that do not report eight-frame averaging.
