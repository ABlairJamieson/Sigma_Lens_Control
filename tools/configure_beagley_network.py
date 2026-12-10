#!/usr/bin/env python3
"""Offline BeagleY network/clock bootstrap, also used by host provisioning."""
import argparse
import ipaddress
import os
from pathlib import Path
import shutil
import subprocess


def backup_write(path, text):
    if path.exists() and path.read_text() == text:
        return
    backup = path.with_name(path.name + '.before-sigma-provision')
    if (path.exists() or path.is_symlink()) and not (backup.exists() or backup.is_symlink()):
        shutil.copy2(path, backup, follow_symlinks=False)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def settings(board, gateway=None, dns=()):
    if not 1 <= board <= 253:
        raise ValueError('board number must be in 1..253 (addresses .2 through .254)')
    subnet = ipaddress.IPv4Network('192.168.50.0/24')
    address = ipaddress.IPv4Address(f'192.168.50.{board + 1}')
    if gateway:
        gateway = ipaddress.IPv4Address(gateway)
        if gateway not in subnet or gateway in (address, subnet.network_address, subnet.broadcast_address):
            raise ValueError('gateway must be another usable address on 192.168.50.0/24')
    servers = [str(ipaddress.IPv4Address(server)) for server in dns]
    return str(address), str(gateway) if gateway else None, servers


def configure(board, gateway=None, dns=(), root=Path('/'), dry_run=False):
    address, gateway, dns = settings(board, gateway, dns)
    network = ('[Match]\nName=eth0\nType=ether\n\n[Link]\nRequiredForOnline=yes\n'
               f'\n[Network]\nAddress={address}/24\nDHCP=no\n')
    # Keep internet settings in a separate drop-in. Without flags, retain it.
    internet = '[Network]\n'
    if gateway:
        internet += f'Gateway={gateway}\n'
    if dns:
        internet += ''.join(f'DNS={server}\n' for server in dns)
    network_path = root / 'etc/systemd/network/10-eth0.network'
    dropin = network_path.with_name(network_path.name + '.d') / '90-daq-internet.conf'
    old_lines = []
    for existing in (network_path, dropin):
        if existing.exists():
            for line in existing.read_text().splitlines():
                if line.startswith(('Gateway=', 'DNS=')) and line not in old_lines:
                    old_lines.append(line)
    if old_lines:
        if not gateway:
            internet += ''.join(line+'\n' for line in old_lines if line.startswith('Gateway='))
        if not dns:
            internet += ''.join(line+'\n' for line in old_lines if line.startswith('DNS='))
    hosts = root / 'etc/hosts'
    lines = hosts.read_text().splitlines() if hosts.exists() else ['127.0.0.1\tlocalhost']
    replacement = f'127.0.1.1\tpch{board}.localdomain\tpch{board}'
    lines = [replacement if line.split() and line.split()[0] == '127.0.1.1' else line for line in lines]
    if not any(line.split() and line.split()[0] == '127.0.1.1' for line in lines):
        lines.append(replacement)
    files = {network_path: network, hosts: '\n'.join(lines)+'\n'}
    if gateway or dns or old_lines:
        files[dropin] = internet
    if dns:
        resolv = root / 'etc/resolv.conf'
        target = str(resolv.readlink()) if resolv.is_symlink() else ''
        if resolv.is_symlink() and 'systemd/resolve/' in target:
            # networkd passes the persistent DNS settings to systemd-resolved.
            pass
        elif resolv.is_symlink() and 'resolvconf/' in target:
            head = root / 'etc/resolvconf/resolv.conf.d/head'
            original = head.read_text() if head.exists() else ''
            begin, end = '# BEGIN sigma DNS\n', '# END sigma DNS\n'
            if begin in original and end in original:
                left, rest = original.split(begin, 1)
                original = left + rest.split(end, 1)[1]
            files[head] = begin + ''.join(f'nameserver {server}\n' for server in dns) + end + original
        elif resolv.is_symlink():
            raise ValueError(f'Unknown resolv.conf manager: {target}; configure DNS with that manager')
        else:
            files[resolv] = ''.join(f'nameserver {server}\n' for server in dns)
    for path, text in files.items():
        if dry_run:
            print(f'--- {path}\n{text}', end='')
        else:
            backup_write(path, text)
    return address


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--board-number', type=int, required=True)
    parser.add_argument('--gateway', help='DAQ address, normally 192.168.50.1')
    parser.add_argument('--dns', action='append', default=[], help='IPv4 DNS server; repeat as needed')
    parser.add_argument('--utc-epoch', type=int, help='Current Unix timestamp from the DAQ; optional clock correction')
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args()
    try:
        settings(args.board_number, args.gateway, args.dns)
        if args.utc_epoch is not None and args.utc_epoch <= 0:
            raise ValueError('utc-epoch must be positive')
        if not args.dry_run and os.geteuid() != 0:
            raise ValueError('Run with sudo, or use --dry-run')
        if not args.dry_run:
            model = Path('/proc/device-tree/model').read_text().rstrip('\0')
            if 'Beagle' not in model:
                raise ValueError('This helper is only for BeagleY boards')
        configure(args.board_number, args.gateway, args.dns, dry_run=args.dry_run)
        if args.dry_run:
            print(f'Would set hostname pch{args.board_number} and reload/reconfigure eth0.')
            if args.utc_epoch:
                print(f'Would set UTC clock from epoch {args.utc_epoch}.')
            return
        run = lambda *cmd: subprocess.run(cmd, check=True)
        if args.utc_epoch:
            run('date', '-u', '-s', '@'+str(args.utc_epoch))
        run('hostnamectl', 'set-hostname', f'pch{args.board_number}')
        run('networkctl', 'reload')
        run('networkctl', 'reconfigure', 'eth0')
        if args.dns and Path('/etc/resolv.conf').is_symlink() and 'resolvconf/' in str(Path('/etc/resolv.conf').readlink()):
            run('resolvconf', '-u')
        if args.utc_epoch and shutil.which('fake-hwclock'):
            run('fake-hwclock', 'save')
        print('Network configured. DAQ forwarding must also be enabled for internet access.')
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f'ERROR: {exc}\n')


if __name__ == '__main__':
    main()
