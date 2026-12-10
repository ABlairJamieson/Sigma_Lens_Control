#!/usr/bin/env python3
"""Bounded native SDK preview benchmark; pauses/restores asi-bridge, never moves lens."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import time


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', default='/tmp/sigma-preview-benchmark.json')
    parser.add_argument('--usb-memory-mb', type=int, choices=range(200,2049), metavar='200..2048')
    parser.add_argument('--frames', type=int, choices=range(1,11), default=4)
    args = parser.parse_args()
    if os.geteuid() != 0:
        parser.error('Use sudo with the host repository .venv/bin/python (service stop/start requires root)')
    import zwoasi as asi
    active = subprocess.run(['systemctl','is-active','--quiet','asi-bridge']).returncode == 0
    power = json.loads(run('/usr/local/bin/carrier-control','status'))['camera_enabled']
    memory_path=Path('/sys/module/usbcore/parameters/usbfs_memory_mb')
    original_memory=memory_path.read_text()
    cam = None
    saved = {}
    rows = []
    try:
        if active:
            run('systemctl','stop','asi-bridge')
        if args.usb_memory_mb is not None:
            memory_path.write_text(str(args.usb_memory_mb)+'\n')
        run('/usr/local/bin/carrier-control','on')
        asi.init('/opt/asi/ASI_linux_mac_SDK/lib/armv8/libASICamera2.so')
        for _ in range(20):
            if asi.get_num_cameras(): break
            time.sleep(.5)
        cam=asi.Camera(0)
        info=cam.get_camera_property(); caps=cam.get_controls()
        for name in ('Exposure','Gain','BandWidth','HighSpeedMode','HardwareBin'):
            if name in caps:
                control=caps[name]['ControlType']; saved[control]=cam.get_control_value(control)
        cam.set_control_value(asi.ASI_EXPOSURE,10000)
        cam.set_control_value(asi.ASI_GAIN,0)
        width,height=int(info['MaxWidth']),int(info['MaxHeight'])
        configs=[('full-bin4-default',4,0,40,None),('full-bin4-band80',4,0,80,None),
                 ('full-bin4-fast',4,1,80,None),('full-bin2-fast',2,1,80,None),
                 ('full-bin1-fast',1,1,80,None),('crop4096-fast',1,1,80,(4096,3072)),
                 ('crop1024-fast',1,1,80,(1024,768))]
        if args.usb_memory_mb is not None:
            configs=[('full-bin4-default',4,0,40,None),('full-bin1-default',1,0,40,None),
                     ('full-bin2-hardware',2,0,40,None),('crop4096-default',1,0,40,(4096,3072))]
        supported=[int(b) for b in info['SupportedBins'] if b]
        for name,bins,high_speed,band,crop in configs:
            if bins not in supported: continue
            hardware_bin=int(name.endswith('hardware'))
            row={'usb_memory_mb':memory_path.read_text().strip(),'hardware_bin':hardware_bin,'name':name,'bins':bins,'high_speed':high_speed,'bandwidth':band,'frames':[]}
            try:
                for cap,value in [('HighSpeedMode',high_speed),('BandWidth',band),('HardwareBin',hardware_bin)]:
                    if cap in caps:
                        cam.set_control_value(caps[cap]['ControlType'],value)
                w=(min(width,crop[0]) if crop else width//bins)//8*8
                h=(min(height,crop[1]) if crop else height//bins)//2*2
                cam.set_roi_format(width=w,height=h,bins=bins,image_type=asi.ASI_IMG_RAW8)
                cam.set_roi_start_position(0,0)
                row['roi']=[w,h]; cam.start_video_capture()
                for n in range(args.frames):
                    t=time.monotonic()
                    try:
                        frame=cam.capture_video_frame(timeout=5000)
                        row['frames'].append({'ms':round((time.monotonic()-t)*1000,2),
                                              'sample_mean':float(frame[::32,::32].mean())})
                    except Exception as exc:
                        row['frames'].append({'ms':round((time.monotonic()-t)*1000,2),'error':str(exc)})
                row['dropped_frames']=cam.get_dropped_frames()
            except Exception as exc:
                row['error']=str(exc)
            finally:
                try: cam.stop_video_capture()
                except Exception: pass
            rows.append(row); print(json.dumps(row),flush=True)
            Path(args.output).write_text(json.dumps({'camera':str(info['Name']),'results':rows},indent=2)+'\n')
    finally:
        try:
            if cam:
                try:
                    try: cam.stop_video_capture()
                    except Exception: pass
                    for control,(value,auto) in saved.items():
                        cam.set_control_value(control,value,auto)
                finally:
                    cam.close()
                    # Dispose before module teardown (some zwoasi destructors close twice).
                    del cam
                    cam=None
        finally:
            try:
                memory_path.write_text(original_memory)
                if not power: run('/usr/local/bin/carrier-control','off')
            finally:
                if active: run('systemctl','start','asi-bridge')
    print('Benchmark complete; original camera power and bridge running state restored.',flush=True)


if __name__=='__main__':
    main()
