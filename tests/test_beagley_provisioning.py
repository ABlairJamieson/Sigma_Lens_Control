"""Check provision configuration in temporary directories; never modify host networking."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('beagley_network', ROOT/'tools/configure_beagley_network.py')
network = importlib.util.module_from_spec(spec)
spec.loader.exec_module(network)


class BeagleYProvisioning(unittest.TestCase):
    def test_pch1_and_address_boundaries(self):
        self.assertEqual(network.settings(1)[0], '192.168.50.2')
        self.assertEqual(network.settings(253)[0], '192.168.50.254')
        for board in (0, 254, -1):
            with self.assertRaises(ValueError): network.settings(board)
        for gateway in ('192.168.50.2', '192.168.50.0', '192.168.50.255', '10.0.0.1', 'bad'):
            with self.assertRaises(ValueError): network.settings(1, gateway)
        with self.assertRaises(ValueError): network.settings(1, dns=['bad'])

    def test_repeat_run_retains_internet_and_original_backups(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root/'etc/systemd/network/10-eth0.network'
            path.parent.mkdir(parents=True)
            path.write_text('[Network]\nAddress=192.168.50.2/24\nGateway=192.168.50.1\nDNS=10.51.1.21\n')
            resolv = root/'etc/resolv.conf'; resolv.write_text('nameserver 192.168.137.1\n')
            hosts = root/'etc/hosts'; hosts.write_text('127.0.0.1 localhost\n127.0.1.1 hkpch0\n::1 localhost\n')
            original = path.read_text()
            network.configure(1, root=root)
            dropin = path.with_name(path.name+'.d')/'90-daq-internet.conf'
            self.assertIn('Gateway=192.168.50.1', dropin.read_text())
            self.assertIn('DNS=10.51.1.21', dropin.read_text())
            network.configure(1, '192.168.50.1', ['10.51.1.20'], root=root)
            expected = dropin.read_text()
            network.configure(1, root=root)
            self.assertEqual(dropin.read_text(), expected)
            self.assertEqual(path.with_name(path.name+'.before-sigma-provision').read_text(), original)
            self.assertEqual(resolv.with_name('resolv.conf.before-sigma-provision').read_text(), 'nameserver 192.168.137.1\n')
            self.assertIn('pch1.localdomain\tpch1', hosts.read_text())
            self.assertIn('::1 localhost', hosts.read_text())

    def test_validation_and_dry_run_do_not_write(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            network.configure(1, '192.168.50.1', ['10.51.1.21'], root=root, dry_run=True)
            self.assertEqual(list(root.iterdir()), [])
            with self.assertRaises(ValueError): network.configure(1, dns=['bad'], root=root)
            self.assertEqual(list(root.iterdir()), [])

    def test_unknown_resolver_rejected_before_edits(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); (root/'etc').mkdir()
            resolv = root/'etc/resolv.conf'
            resolv.symlink_to('/run/other-resolver.conf')
            with self.assertRaises(ValueError):
                network.configure(1, dns=['10.51.1.21'], root=root)
            self.assertTrue(resolv.is_symlink())
            self.assertFalse((root/'etc/systemd').exists())

    def test_managed_resolver_is_preserved(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); (root/'etc').mkdir()
            resolv = root/'etc/resolv.conf'
            resolv.symlink_to('/run/systemd/resolve/stub-resolv.conf')
            network.configure(1, dns=['10.51.1.21'], root=root)
            self.assertTrue(resolv.is_symlink())
            resolv.unlink(); resolv.symlink_to('/run/resolvconf/resolv.conf')
            network.configure(1, dns=['10.51.1.21'], root=root)
            head = root/'etc/resolvconf/resolv.conf.d/head'
            first = head.read_text()
            network.configure(1, dns=['10.51.1.21'], root=root)
            self.assertEqual(head.read_text(), first)
            self.assertTrue(resolv.is_symlink())

    def test_provisioning_and_forwarding_dry_runs(self):
        result = subprocess.run(['bash', str(ROOT/'tools/provision_beagley.sh'), '--board-number', '01', '--camera-id', '01', '--gateway', '192.168.50.1', '--dns', '10.51.1.21', '--utc-epoch', '1796932800', '--dry-run'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('pch1', result.stdout)
        self.assertIn('tools/install_pch_clock.sh', result.stdout)
        self.assertIn('Address=192.168.50.2/24', result.stdout)
        self.assertIn('Gateway=192.168.50.1', result.stdout)
        self.assertIn('--camera-id 1 --prepare-only', result.stdout)
        self.assertNotIn('--flash', result.stdout)
        args = ['bash', str(ROOT/'tools/share_camera_internet.sh'), '--lan', 'eno1np0', '--uplink', 'eno2np1', '--dry-run']
        result = subprocess.run(args, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('MASQUERADE', result.stdout)
        self.assertIn('ESTABLISHED', result.stdout)
        self.assertNotIn('address replace', result.stdout)
        self.assertNotIn(' -F', result.stdout)
        for invalid in (['--lan', 'same', '--uplink', 'same'], ['--lan', 'eth0', '--uplink', 'eth1', '--subnet', 'bad']):
            result = subprocess.run(['bash', str(ROOT/'tools/share_camera_internet.sh'), *invalid, '--dry-run'], capture_output=True)
            self.assertNotEqual(result.returncode, 0)


if __name__ == '__main__':
    unittest.main()
