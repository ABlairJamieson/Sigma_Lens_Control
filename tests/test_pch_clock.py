import unittest
from unittest.mock import patch
from tools import pch_clock
from cm5_setup import install

class ClockTest(unittest.TestCase):
    @patch.object(install, 'run')
    def test_cm5_base_installs_clock_helper(self, run):
        install.finish_base_setup()
        run.assert_any_call('bash', install.ROOT / 'tools/install_pch_clock.sh')

    @patch.object(pch_clock.time, 'clock_settime_ns')
    def test_rejects_invalid_input(self, settime):
        for line in ('pch4 1800000000000\n', 'pch3 1000000000000\n',
                     'pch3 1800000000000 extra\n', 'pch3 -1\n'):
            with self.assertRaises(ValueError):
                pch_clock.sync(line, 'pch3')
        settime.assert_not_called()

    @patch.object(pch_clock.time, 'clock_settime_ns')
    def test_correction_and_deadband(self, settime):
        for offset in (-4000000, 4000000, 500):
            target = 1800000000000
            before = target + offset
            after = target if abs(offset) > 1000 else before
            with patch.object(pch_clock.time, 'time_ns', side_effect=[before*1000000, after*1000000]):
                result = pch_clock.sync(f'pch3 {target}\n', 'pch3')
            self.assertEqual(result, f'OK pch3 {after} {after-before}')
            if after == target:
                settime.assert_called_once_with(pch_clock.time.CLOCK_REALTIME, target*1000000)
            else:
                settime.assert_not_called()
            settime.reset_mock()
