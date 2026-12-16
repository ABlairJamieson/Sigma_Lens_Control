"""Read-only PCH inventory. Sent over authenticated SSH, no host install required."""
import hashlib
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import time


def output(*args):
    return subprocess.check_output(args, text=True, timeout=3, stderr=subprocess.DEVNULL)


def bridge(service, script):
    pid = int(output('systemctl', 'show', service, '-p', 'MainPID', '--value'))
    if not pid:
        return {'state': 'stopped'}
    proc = Path('/proc') / str(pid)
    args = (proc / 'cmdline').read_bytes().decode().split('\0')
    path = next((Path(arg) for arg in args if Path(arg).name == script), None)
    if not path:
        return {'state': 'unknown'}
    path = (proc / 'cwd' / path).resolve()
    ticks = int((proc / 'stat').read_text().rsplit(')', 1)[1].split()[19])
    start = time.time() - float(Path('/proc/uptime').read_text().split()[0]) + ticks / os.sysconf('SC_CLK_TCK')
    files = [path]
    if script == 'asi_bridge.py':
        files.append(path.with_name('beagley_temperature.py'))
    hashes = {f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in files if f.is_file()}
    changed = any(f.is_file() and f.stat().st_mtime > start + 1 for f in files)
    return {'state': 'restart' if changed else 'running', 'files': hashes, 'pid': pid}


def firmware(pid):
    # Do not open the serial device or compete with another lens client.
    rows = output('journalctl', '-q', '-b', '-u', 'teensy-bridge', '_PID='+str(pid),
                  '-n', '60', '-o', 'json', '--output-fields=MESSAGE')
    for row in reversed(rows.splitlines()):
        entry = json.loads(row)
        age = time.monotonic() - int(entry['__MONOTONIC_TIMESTAMP']) / 1e6
        msg = entry.get('MESSAGE')
        if not isinstance(msg, str) or not msg.startswith('[SER->BRIDGE]') or not 0 <= age <= 30:
            continue
        match = re.search(r'ID:\d+,FW:([^,\s]{1,32}),', msg)
        if match:
            return match[1]
    return ''


if __name__ == '__main__':
    result = {'host': socket.gethostname().split('.')[0]}
    for key in ('asi', 'teensy'):
        try:
            result[key] = bridge(key+'-bridge', key+'_bridge.py')
        except (OSError, ValueError, IndexError, subprocess.SubprocessError):
            result[key] = {'state': 'unknown'}
    if result['teensy'].get('pid'):
        try:
            result['firmware'] = firmware(result['teensy']['pid'])
        except (OSError, ValueError, KeyError, subprocess.SubprocessError):
            pass
    print(json.dumps(result))
