import unittest
from unittest.mock import patch

from tools.check_awake import observe


class TestActivityReport(unittest.TestCase):
    def setUp(self):
        self.now = 0
        timer = patch("tools.check_awake.time")
        self.addCleanup(timer.stop)
        clock = timer.start()
        clock.monotonic.side_effect = lambda: self.now
        clock.sleep.side_effect = self.sleep

    def sleep(self, seconds):
        self.now += seconds

    def status(self, count, session="one"):
        report = dict(version="0.0.15", scope="foreground_nro", battery="98%", power_source="battery",
                      keep_awake=dict(active=True, reports=count, result=0))
        return dict(online=True, session=session, report=report)

    def test_idle_without_device_commands(self):
        result = observe(lambda: self.status(4+self.now//20), 65)
        self.assertEqual((result["samples"], result["new_reports"]), (14, 3))
        self.assertEqual(result["battery"], "98%")
        self.assertEqual(observe(lambda: self.status(1), 0)["samples"], 1)

    def test_no_false_pass_on_stale_or_changed_device(self):
        for get, message in (
            (lambda: self.status(1), "No new"),
            (lambda: self.status(2 if not self.now else 1), "reset"),
            (lambda: self.status(1, "two" if self.now else "one"), "session changed"),
            (lambda: dict(online=False), "offline"),
        ):
            self.now = 0
            with self.assertRaisesRegex(RuntimeError, message):
                observe(get, 80)

    def test_service_failure_and_legacy_device(self):
        status = self.status(1)
        status["report"]["keep_awake"].update(active=False, result=1234)
        with self.assertRaisesRegex(RuntimeError, "1234"):
            observe(lambda: status, 0)
        del status["report"]["keep_awake"]
        with self.assertRaisesRegex(RuntimeError, "0.0.15"):
            observe(lambda: status, 0)
