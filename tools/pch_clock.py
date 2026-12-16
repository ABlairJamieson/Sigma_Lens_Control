#!/usr/bin/python3 -IS
"""Installed root-owned. Accept one PCH name and UTC epoch in milliseconds."""
import re
import signal
import socket
import sys
import time


def sync(line, hostname):
    match = re.fullmatch(r'(pch[1-9][0-9]{0,2}) ([0-9]{13})\n', line)
    if not match or match[1] != hostname:
        raise ValueError("Invalid request or wrong PCH")
    target = int(match[2])
    if not 1704067200000 <= target < 4102444800000:  # 2024 through 2099
        raise ValueError("Workstation time outside supported range")
    before = time.time_ns() // 1000000
    if abs(target - before) > 1000:
        time.clock_settime_ns(time.CLOCK_REALTIME, target * 1000000)
    after = time.time_ns() // 1000000
    if abs(target - after) > 1000:
        raise RuntimeError("Clock verification failed")
    return f"OK {hostname} {after} {after - before}"


if __name__ == '__main__':
    signal.alarm(10)
    print('READY', flush=True)
    print(sync(sys.stdin.readline(64), socket.gethostname().split('.')[0]))
