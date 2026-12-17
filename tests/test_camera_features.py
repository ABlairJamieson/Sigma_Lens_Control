"""Hardware-free bridge/CLI tests. SDK calls are replaced, JPEG/TIFF encoding is real."""
import importlib.util
import io
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time
import types
import unittest
from unittest.mock import patch

import cv2
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
SDK = types.ModuleType("zwoasi")
SDK.ASI_IMG_RAW8, SDK.ASI_IMG_RAW16, SDK.ASI_EXPOSURE, SDK.ASI_GAIN = 0, 2, 1, 2
sys.modules["zwoasi"] = SDK
spec = importlib.util.spec_from_file_location("asi_bridge_test", ROOT/"asi_bridge/asi_bridge.py")
bridge_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge_module)
bridge_module.log = lambda message: None


class Camera:
    def __init__(self):
        self.roi = [640, 480, 1, SDK.ASI_IMG_RAW16]
        self.controls = {SDK.ASI_EXPOSURE: 30000, SDK.ASI_GAIN: 50}
        self.video = False
        self.captures = 0

    def set_roi_format(self, width, height, bins, image_type):
        assert not self.video
        assert width % 8 == 0 and height % 2 == 0
        self.roi = [width, height, bins, image_type]

    def get_roi_format(self):
        return self.roi

    def set_roi_start_position(self, x, y):
        assert (x, y) == (0, 0)

    def set_control_value(self, control, value):
        if value < 0:
            raise ValueError("Negative control")
        self.controls[control] = value

    def get_control_value(self, control):
        return [self.controls[control], False]

    def start_video_capture(self):
        assert not self.video
        self.video = True

    def stop_video_capture(self):
        assert self.video
        self.video = False

    def capture_video_frame(self, timeout):
        assert self.video and timeout > self.controls[SDK.ASI_EXPOSURE] / 1000
        return np.full((self.roi[1], self.roi[0]), 128, dtype=np.uint8)

    def capture(self):
        assert not self.video and self.roi == [640, 480, 1, SDK.ASI_IMG_RAW16]
        self.captures += 1
        return np.arange(640*480, dtype=np.uint16).reshape(480, 640)


class MemoryConnection:
    def __init__(self):
        self.data = bytearray()

    def sendall(self, data):
        self.data.extend(data)


def bridge():
    instance = bridge_module.ASIBridge()
    instance.cam = Camera()
    instance.info = {"Name": "Fake ASI6200MM", "MaxWidth": 640, "MaxHeight": 480, "SupportedBins": [1, 2, 4]}
    instance.controls = {}
    return instance


class Server:
    def __init__(self, handler):
        self.socket = socket.socket()
        self.socket.bind(("127.0.0.1", 0))
        self.port = self.socket.getsockname()[1]
        self.socket.listen()
        self.handler = handler
        self.clients = []
        self.thread = threading.Thread(target=self.accept, daemon=True)
        self.thread.start()

    def accept(self):
        while True:
            try:
                conn, addr = self.socket.accept()
            except OSError:
                return
            self.clients.append(conn)
            threading.Thread(target=self.handler, args=(conn, addr), daemon=True).start()

    def close(self):
        for client in self.clients:
            try:
                client.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            client.close()
        self.socket.close()


class CameraFeatures(unittest.TestCase):
    def test_full_preview_preserves_unbinned_exposure_at_small_display_sizes(self):
        b = bridge(); owner = MemoryConnection()
        self.assertIsNone(b.live_frame({"max_width":160,"max_height":120,
                                       "exposure_us":10000,"gain":0}, owner))
        self.assertEqual(b.cam.roi, [640,480,1,SDK.ASI_IMG_RAW8])
        header, payload = bytes(owner.data).split(b"\n",1)
        self.assertEqual(json.loads(header)["exposure_us"],10000)
        image = cv2.imdecode(np.frombuffer(payload,dtype=np.uint8),cv2.IMREAD_GRAYSCALE)
        self.assertEqual(image.shape,(120,160))
        self.assertAlmostEqual(float(image.mean()),128,delta=1)


    def test_diagnostics_partial_controls_and_temperature_units(self):
        b = bridge()
        b.controls = {"Temperature": {"ControlType": 8},
                      "CoolPowerPerc": {"ControlType": 15},
                      "Broken": {"ControlType": 99}}
        b.cam.controls.update({8: -125, 15: 47})
        SDK.ASI_COOLER_POWER_PERC = 15
        d = b.diagnostics()
        self.assertEqual(d["sensor_temperature_c"], -12.5)
        self.assertEqual(d["cooler_power_percent"], 47)
        self.assertIsNone(d["fpga_temperature_c"])
        self.assertFalse(d["fpga_temperature_available"])
        self.assertIn("Broken", d["errors"])
        self.assertEqual(d["controls"]["Temperature"]["value"], -125)
        self.assertEqual(b.status()["cmd"], "status")

    def test_capture_error_preserves_sdk_diagnostics(self):
        b = bridge()
        class CaptureFailure(Exception):
            exposure_status = 3
        def fail():
            raise CaptureFailure("Could not capture image")
        b.cam.capture = fail
        response = b.handle_request({"cmd": "capture_stream"}, MemoryConnection())
        self.assertFalse(response["ok"])
        self.assertEqual(response["diagnostics"]["capture_failures"], 1)
        self.assertEqual(response["diagnostics"]["last_capture_error"]["exposure_status"], 3)

    def test_live_timeout_retries_then_recovers_and_stops_on_persistent_failure(self):
        b = bridge()
        owner = MemoryConnection()
        original = b.cam.capture_video_frame
        calls = []
        class SDKTimeout(Exception):
            error_code = 11
        def delayed(timeout):
            calls.append(timeout)
            if len(calls) <= 2:
                raise SDKTimeout("Timeout")
            return original(timeout)
        b.cam.capture_video_frame = delayed
        request = {"cmd": "live_frame", "exposure_us": 10000}
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertIsNone(b.live_frame(request, owner))
        self.assertGreaterEqual(calls[0], 8000)
        self.assertEqual(b.live_timeouts, 0)
        self.assertFalse(b.live_warming)
        def fail(timeout):
            raise SDKTimeout("Timeout")
        b.cam.capture_video_frame = fail
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertTrue(b.live_frame(request, owner)["busy"])
        restarted = b.live_frame(request, owner)
        self.assertTrue(restarted["busy"])
        self.assertEqual(restarted["retry_reason"],"stream_restart")
        self.assertFalse(b.video_running)
        self.assertIs(b.live_owner,owner)
        self.assertTrue(b.handle_request({"cmd":"carrier_read"},owner)["diagnostics"]["live_active"])
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertFalse(b.live_frame(request, owner)["ok"])
        self.assertFalse(b.video_running)
        self.assertIsNone(b.live_owner)
        self.assertEqual(b.cam.get_roi_format()[3], SDK.ASI_IMG_RAW16)

    def test_live_stream_restart_recovers_and_focus_discards_stale_frames(self):
        b = bridge(); owner=MemoryConnection(); original=b.cam.capture_video_frame
        class SDKTimeout(Exception):
            error_code=11
        attempts=[]
        def capture(timeout):
            attempts.append(timeout)
            if len(attempts)<=3: raise SDKTimeout("Timeout")
            return original(timeout)
        b.cam.capture_video_frame=capture
        request={"view_mode":"focus","focus_token":"lens-position"}
        for _ in range(2): self.assertTrue(b.live_frame(request,owner)["busy"])
        self.assertEqual(b.live_frame(request,owner)["retry_reason"],"stream_restart")
        self.assertIsNone(b.live_frame(request,owner))
        self.assertEqual(len(attempts),6)  # restart discards two frames, then delivers one
        self.assertEqual(b.live_restarts,0)
        header=json.loads(bytes(owner.data).split(b"\n",1)[0])
        self.assertEqual(header["focus_token"],"lens-position")
        self.assertFalse(b.live_restart_pending)

    def test_full_view_wait_budget_and_shared_focus_startup_deadline(self):
        b=bridge(); owner=MemoryConnection(); waits=[]; original=b.cam.capture_video_frame
        def capture(timeout):
            waits.append(timeout); return original(timeout)
        b.cam.capture_video_frame=capture
        b.live_frame({"exposure_us":10000},owner)
        b.live_frame({"exposure_us":10000},owner)
        self.assertGreaterEqual(waits[-1],6000)
        b.release_live(owner); waits.clear(); owner.data.clear()
        # Two startup frames consume the request's budget; a third SDK call
        # must not receive another independent 8-second allowance.
        with patch.object(bridge_module.time,"monotonic",side_effect=[0,0,4,9]):
            result=b.live_frame({"view_mode":"focus","focus_token":"new-position"},owner)
        self.assertTrue(result["busy"])
        self.assertEqual(len(waits),2)
        self.assertLess(waits[1],waits[0])
        self.assertEqual(b.live_discard_remaining,0)

    def test_late_camera_retries_without_client_and_serializes_sdk_access(self):
        b = bridge()
        b.cam = None
        attempts = []
        def initialize():
            attempts.append(1)
            if len(attempts) == 1:
                raise RuntimeError("No ASI cameras detected")
            b.cam = Camera()
            b.info = {"Name": "Late camera"}
        b.init_camera = initialize
        self.assertFalse(b.retry_camera_once())
        self.assertIsNone(b.cam)
        b.lock.acquire()
        try:
            self.assertFalse(b.retry_camera_once())
            self.assertEqual(len(attempts), 1)
        finally:
            b.lock.release()
        self.assertTrue(b.retry_camera_once())
        self.assertTrue(b.retry_camera_once())
        self.assertEqual(len(attempts), 2)

    def test_failed_camera_initialization_closes_partial_camera(self):
        b = bridge()
        closed = []
        def initialize():
            b.cam = types.SimpleNamespace(close=lambda: closed.append(True))
            raise RuntimeError("Initialization failed")
        b._initialize_camera = initialize
        with self.assertRaises(RuntimeError):
            b.init_camera()
        self.assertEqual(closed, [True])
        self.assertIsNone(b.cam)
        self.assertIsNone(b.info)
        self.assertIsNone(b.controls)

    def test_live_controls_update_without_video_restart(self):
        b = bridge()
        owner = MemoryConnection()
        b.live_frame({"exposure_us": 10000, "gain": 7}, owner)
        original_start = b.cam.start_video_capture
        b.cam.start_video_capture = lambda: self.fail("Changing exposure/gain restarted video")
        owner.data.clear()
        b.live_frame({"exposure_us": 25000, "gain": 90}, owner)
        header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual((header["exposure_us"], header["gain"]), (25000, 90))
        self.assertTrue(b.cam.video)
        b.cam.start_video_capture = original_start
        self.assertEqual(b.state["exposure_us"], 30000)  # still settings remain separate

    def test_focus_roi_fresh_tokens_and_uncompressed_metric(self):
        b = bridge()
        b.info.update(MaxWidth=9576, MaxHeight=6388)
        starts = []
        b.cam.set_roi_start_position = lambda x, y: starts.append((x, y))
        count = []
        def frame(timeout):
            count.append(1)
            # Deterministic scene detail, identical for every frame.
            rng = np.random.default_rng(42)
            return rng.integers(30, 220, (b.cam.roi[1], b.cam.roi[0]), dtype=np.uint8)
        b.cam.capture_video_frame = frame
        owner = MemoryConnection()
        req = {"view_mode": "focus", "focus_token": "position-1", "jpeg_quality": 30}
        b.live_frame(req, owner)
        first = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(b.cam.roi, [1024, 768, 1, SDK.ASI_IMG_RAW8])
        self.assertEqual(starts, [(4272, 2810)])
        self.assertEqual(len(count), 3)  # two stale/startup frames discarded
        owner.data.clear()
        b.live_frame(dict(req, jpeg_quality=95, max_width=640), owner)
        second = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(first["focus_score"], second["focus_score"])  # before resize/JPEG
        self.assertGreater(first["focus_score"], 0)
        self.assertEqual(len(count), 4)
        owner.data.clear()
        b.live_frame(dict(req, focus_token="position-2"), owner)
        self.assertEqual(len(count), 7)

    def test_fresh_focus_timeout_budget_is_not_reset_by_token(self):
        b = bridge()
        class SDKTimeout(Exception):
            error_code = 11
        def timeout(timeout):
            raise SDKTimeout("Timeout")
        b.cam.capture_video_frame = timeout
        owner = MemoryConnection()
        request = {"view_mode": "focus", "focus_token": "position-1"}
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertEqual(b.live_frame(request, owner)["retry_reason"],"stream_restart")
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertTrue(b.live_frame(request, owner)["busy"])
        self.assertFalse(b.live_frame(request, owner)["ok"])
        self.assertIsNone(b.live_owner)

    def test_selected_focus_roi_aligns_clamps_and_only_restarts_crop(self):
        b = bridge()
        b.info.update(MaxWidth=9576, MaxHeight=6388)
        starts = []
        b.cam.set_roi_start_position = lambda x, y: starts.append((x, y))
        owner = MemoryConnection()
        b.live_frame({"view_mode": "focus", "focus_x": .75, "focus_y": .25}, owner)
        header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(header["focus_roi"], {"x": 6664, "y": 1212, "width": 1024, "height": 768})
        self.assertEqual(starts, [(6664, 1212)])
        owner.data.clear()
        b.live_frame({"view_mode": "focus", "focus_x": 1, "focus_y": 0}, owner)
        self.assertEqual(starts[-1], (8552, 0))
        self.assertEqual(len(starts), 2)
        owner.data.clear()
        b.live_frame({"view_mode": "full"}, owner)
        b.cam.start_video_capture = lambda: self.fail("ROI selection restarted full-field video")
        owner.data.clear()
        b.live_frame({"view_mode": "full", "focus_x": 0, "focus_y": 1}, owner)
        header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(header["focus_roi"]["x"], 0)
        self.assertEqual(header["focus_roi"]["y"], 5620)
        self.assertEqual(header["frame_region"]["x"], 0)

    def test_full_field_sharpness_scores_selected_region(self):
        b = bridge()
        b.info.update(MaxWidth=2048, MaxHeight=1024, SupportedBins=[1])
        yy, xx = np.indices((1024, 2048))
        image = np.full((1024, 2048), 128, dtype=np.uint8)
        image[:, 1024:] = ((xx[:, 1024:]//8 + yy[:, 1024:]//8) % 2 * 160 + 40).astype(np.uint8)
        b.cam.capture_video_frame = lambda timeout: image
        owner = MemoryConnection()
        b.live_frame({"focus_x": .25}, owner)
        first = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        owner.data.clear()
        b.live_frame({"focus_x": .75}, owner)
        second = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(first["focus_score"], 0)
        self.assertGreater(second["focus_score"], 100)

    def test_small_focus_regions_score_exact_unbinned_pixels_only(self):
        for size in (50, 100):
            with self.subTest(size=size):
                b = bridge()
                yy, xx = np.indices((480, 640))
                image = ((xx//4 + yy//4) % 2 * 120 + 60).astype(np.uint8)
                left, top = 320-size//2, 240-size//2
                image[top:top+size, left:left+size] = 128
                b.cam.capture_video_frame = lambda timeout: image
                owner = MemoryConnection()
                request = dict(view_mode="focus", focus_size=size)
                b.live_frame(request, owner)
                header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
                self.assertEqual(header["focus_roi"], dict(x=left, y=top, width=size, height=size))
                self.assertEqual(header["focus_score"], 0)  # sharp surroundings excluded
                self.assertEqual(header["mean_level"], 128)
                self.assertEqual(header["frame_region"]["width"], 640)  # context retained
                # A feature at the box edge must count, with no hidden 10% inset.
                image[top, left] = 255
                owner.data.clear()
                b.live_frame(request, owner)
                header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
                self.assertAlmostEqual(header["mean_level"], 128 + 127/(size*size))
                self.assertGreater(header["focus_score"], 0)

    def test_focus_averages_raw_pixels_before_sharpness_and_resets_each_request(self):
        b = bridge(); owner = MemoryConnection(); count = []
        yy, xx = np.indices((480, 640)); noise = ((xx%2)*2-1)*30
        def frame(timeout):
            sign = 1 if len(count)%2 else -1
            count.append(1)
            return (128 + sign*noise).astype(np.uint8)
        b.cam.capture_video_frame = frame
        request = dict(view_mode="focus", focus_size=50, focus_average=8)
        b.live_frame(request,owner)
        header=json.loads(bytes(owner.data).split(b"\n",1)[0])
        self.assertEqual(len(count),8)
        self.assertEqual(header['focus_average'],8)
        self.assertEqual(header['mean_level'],128)
        self.assertEqual(header['focus_score'],0)  # raw noise canceled before nonlinear metric
        b.cam.capture_video_frame=lambda timeout: np.full((480,640),160,dtype=np.uint8)
        owner.data.clear(); b.live_frame(request,owner)
        header=json.loads(bytes(owner.data).split(b"\n",1)[0])
        self.assertEqual(header['mean_level'],160)  # no mixing with the previous position/request
        for invalid in (0,2,9,8.0,True,"8"):
            self.assertFalse(b.live_frame(dict(request,focus_average=invalid),owner)['ok'])
        self.assertFalse(b.live_frame(dict(request,view_mode='full'),owner)['ok'])
        self.assertFalse(b.live_frame(dict(request,focus_size=0),owner)['ok'])

    def test_average_preserves_clipping_and_discards_timed_out_partial_sum(self):
        b=bridge(); owner=MemoryConnection(); count=[]
        def clipped(timeout):
            value=255 if not count else 100
            count.append(1)
            return np.full((480,640),value,dtype=np.uint8)
        b.cam.capture_video_frame=clipped
        request=dict(view_mode='focus',focus_size=50,focus_average=8)
        b.live_frame(request,owner)
        header=json.loads(bytes(owner.data).split(b"\n",1)[0])
        self.assertAlmostEqual(header['mean_level'],119.375)
        self.assertEqual(header['saturated_fraction'],1.0)
        class SDKTimeout(Exception):
            error_code=11
        count.clear()
        def partial(timeout):
            count.append(1)
            if len(count)==4: raise SDKTimeout('Timeout')
            return np.full((480,640),50,dtype=np.uint8)
        owner.data.clear(); b.cam.capture_video_frame=partial
        self.assertTrue(b.live_frame(request,owner)['busy'])
        self.assertEqual(owner.data,bytearray())
        b.cam.capture_video_frame=lambda timeout: np.full((480,640),160,dtype=np.uint8)
        b.live_frame(request,owner)
        header=json.loads(bytes(owner.data).split(b"\n",1)[0])
        self.assertEqual(header['mean_level'],160)

    def test_small_focus_regions_clamp_at_edges_and_reject_bad_sizes(self):
        b = bridge(); owner = MemoryConnection()
        b.live_frame(dict(view_mode="focus", focus_size=50, focus_x=1, focus_y=0), owner)
        header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(header["focus_roi"], dict(x=590, y=0, width=50, height=50))
        b.cam.start_video_capture = lambda: self.fail("Scoring size change restarted the SDK")
        owner.data.clear()
        b.live_frame(dict(view_mode="focus", focus_size=100, focus_x=1, focus_y=0), owner)
        header = json.loads(bytes(owner.data).split(b"\n", 1)[0])
        self.assertEqual(header["focus_roi"], dict(x=540, y=0, width=100, height=100))
        for invalid in (49, 51, -1, 100.0, "50", True, None):
            self.assertFalse(b.live_frame(dict(focus_size=invalid), owner)["ok"])

    def test_focus_roi_rejects_invalid_coordinates(self):
        b = bridge()
        for invalid in (-.01, 1.01, float("nan"), float("inf"), "0.5", None, True):
            self.assertFalse(b.live_frame({"focus_x": invalid}, MemoryConnection())["ok"])
        self.assertFalse(b.video_running)

    def test_carrier_read_never_initializes_camera(self):
        from unittest.mock import patch
        b = bridge()
        b.cam = None
        b.init_camera = lambda: self.fail("Carrier read tried to open camera")
        with patch.object(bridge_module, "carrier_request", return_value={"available": True, "camera_enabled": False}):
            reply = b.handle_request({"cmd": "carrier_read"}, MemoryConnection())
        self.assertTrue(reply["ok"])
        self.assertFalse(reply["carrier"]["camera_enabled"])
        self.assertFalse(reply["diagnostics"]["live_active"])

    def test_live_to_still_and_back(self):
        camera = bridge()
        live = MemoryConnection()
        self.assertIsNone(camera.live_frame({"max_width": 320, "max_height": 240}, live))
        header, jpeg = bytes(live.data).split(b"\n", 1)
        header = json.loads(header)
        self.assertEqual(header["nbytes"], len(jpeg))
        image = cv2.imdecode(np.frombuffer(jpeg, np.uint8), cv2.IMREAD_GRAYSCALE)
        self.assertEqual(image.shape, (240, 320))
        self.assertTrue(camera.cam.video)
        still = MemoryConnection()
        camera.capture_stream({"exposure_us": 12345, "gain": 7}, still)
        header, pixels = bytes(still.data).split(b"\n", 1)
        header = json.loads(header)
        self.assertEqual((header["w"], header["h"], header["pixfmt"]), (640, 480, "raw16_le"))
        self.assertEqual(header["exposure_us"], 12345)
        self.assertEqual(header["gain"], 7)
        self.assertEqual(len(pixels), 640*480*2)
        self.assertFalse(camera.cam.video)
        live.data.clear()
        camera.live_frame({}, live)
        self.assertTrue(camera.cam.video)
        camera.release_live(live)
        self.assertFalse(camera.cam.video)
        self.assertIsNone(camera.live_owner)
        self.assertEqual(camera.cam.roi, [640, 480, 1, SDK.ASI_IMG_RAW16])
        self.assertEqual(camera.cam.controls[SDK.ASI_EXPOSURE], 12345)

    def test_bad_live_request_leaves_still_available(self):
        camera = bridge()
        result = camera.live_frame({"max_width": 99999}, MemoryConnection())
        self.assertFalse(result["ok"])
        self.assertFalse(camera.cam.video)
        camera.capture_stream({}, MemoryConnection())
        self.assertEqual(camera.cam.captures, 1)

    def test_live_client_retries_when_still_owns_sdk(self):
        camera = bridge()
        server = Server(lambda conn, addr: bridge_module.client_thread(camera, conn, addr))
        try:
            with socket.create_connection(("127.0.0.1", server.port), timeout=2) as client:
                with client.makefile("rb") as stream:
                    with camera.lock:
                        client.sendall(b'{"cmd":"live_frame"}\n')
                        self.assertTrue(json.loads(stream.readline())["busy"])
                    client.sendall(b'{"cmd":"live_frame","max_width":320,"max_height":240}\n')
                    header = json.loads(stream.readline())
                    self.assertEqual(header["pixfmt"], "jpeg")
                    self.assertEqual(len(stream.read(header["nbytes"])), header["nbytes"])
            deadline = time.monotonic()+2
            while camera.video_running and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertFalse(camera.video_running)
            self.assertIsNone(camera.live_owner)
        finally:
            server.close()

    def lens_handler(self, conn, addr):
        focus, aperture = 8270, 4352
        try:
            with conn.makefile("rb") as stream:
                for line in stream:
                    command = line.decode().strip().split()
                    if not command:
                        continue
                    if command[0] == "SF":
                        focus = int(command[1])
                    elif command[0] == "SA":
                        aperture = int(command[1])
                    elif command[0] == "ST":
                        conn.sendall(f"ID:7,FW:1.0.0,S:RegularMessaging,F:{focus},A:{aperture},T:23.5,H:45,Bx:1,Gx:0.01\n".encode())
        except OSError:
            pass

    def cli(self, temporary, *extra, camera=None, lens_handler=None):
        camera = camera or bridge()
        lens_server = Server(lens_handler or self.lens_handler)
        camera_server = Server(lambda conn, addr: bridge_module.client_thread(camera, conn, addr))
        try:
            config = Path(temporary)/"slots.json"
            config.write_text(json.dumps({"3": {"host": "127.0.0.1", "lens_port": lens_server.port, "camera_port": camera_server.port}}))
            return subprocess.run([sys.executable, str(ROOT/"tools/capture_camera.py"), "--slot", "3", "--config", str(config),
                                   "--focus-raw", "9000", "--aperture", "2.8", "--exposure-ms", "12.345", "--gain", "17", *extra],
                                  capture_output=True, text=True, timeout=10)
        finally:
            lens_server.close()
            camera_server.close()

    def test_cli_series_and_metadata(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = str(Path(temporary)/"calibration_{index:04d}.tiff")
            result = self.cli(temporary, "--output", output, "--count", "2")
            self.assertEqual(result.returncode, 0, result.stderr)
            replies = [json.loads(line) for line in result.stdout.splitlines()]
            self.assertEqual(len(replies), 2)
            for i, reply in enumerate(replies, 1):
                path = Path(temporary)/f"calibration_{i:04d}.tiff"
                metadata = json.loads(Path(str(path)+".json").read_text())
                self.assertTrue(reply["ok"])
                self.assertEqual(metadata["slot"], 3)
                self.assertEqual(metadata["firmware_version"], "1.0.0")
                self.assertEqual(metadata["lens_telemetry_before"]["values"]["F"], "9000")
                self.assertEqual(metadata["lens_telemetry_before"]["values"]["T"], "23.5")
                self.assertEqual(metadata["camera_reported"]["exposure_us"], 12345)
                self.assertEqual(metadata["camera_reported"]["gain"], 17)
                with Image.open(path) as image:
                    self.assertEqual(image.size, (640, 480))
                    self.assertEqual(image.getpixel((1, 0)), 1)
                    self.assertEqual(image.getpixel((639, 479)), (640*480-1)%65536)
                    self.assertEqual(json.loads(image.tag_v2[270])["firmware_version"], "1.0.0")
            existing = Path(temporary)/"calibration_0001.tiff"
            before = existing.read_bytes()
            result = self.cli(temporary, "--output", str(existing))
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(existing.read_bytes(), before)

    def test_unconfirmed_settings_never_expose(self):
        def stuck_lens(conn, addr):
            try:
                with conn.makefile("rb") as stream:
                    for line in stream:
                        if line.strip() == b"ST":
                            conn.sendall(b"ID:7,FW:1.0.0,S:RegularMessaging,F:8270,A:4352\n")
            except OSError:
                pass
        camera = bridge()
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)/"bad.tiff"
            result = self.cli(temporary, "--output", str(path), "--settle-timeout", "0.2", camera=camera, lens_handler=stuck_lens)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(path.exists())
            self.assertEqual(camera.cam.captures, 0)

    def test_cli_truncated_image_leaves_no_partial_files(self):
        camera = bridge()
        def truncated(req, conn):
            conn.sendall(b'{"ok":true,"cmd":"capture_stream","pixfmt":"raw16_le","w":640,"h":480,"nbytes":614400}\nshort')
            conn.shutdown(socket.SHUT_WR)
            return None
        camera.capture_stream = truncated
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)/"incomplete.tiff"
            result = self.cli(temporary, "--output", str(path), camera=camera)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(path.exists())
            self.assertFalse(Path(str(path)+".json").exists())
            self.assertFalse(list(Path(temporary).glob(".capture-*")))


if __name__ == "__main__":
    unittest.main()
