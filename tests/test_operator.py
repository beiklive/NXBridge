"""Operator tests use in-memory HTTP responses and a temporary, unpaired config."""
import argparse
from contextlib import redirect_stdout
from email.message import Message
from io import BytesIO, StringIO
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from host import operator_client as op


SESSION = "0a" * 8
STATUS = dict(online=True, features=["step"], session=SESSION)
FAST = dict(STATUS, features=["step", "native_step", "batch", "preview"])
JPEG = b"\xff\xd8frame\xff\xd9"


class Response(BytesIO):
    def __init__(self, data, code=200):
        self.status = code
        self.reason = "error"
        self.headers = Message()
        self.length = None
        self.headers["Content-Type"] = "image/jpeg" if isinstance(data, bytes) else "application/json"
        super().__init__(data if isinstance(data, bytes) else json.dumps(data).encode())


class TestOperator(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.config = self.root / "op.json"
        self.config.write_text('{"origin":"https://127.0.0.1:9444","operator":"test"}')
        self.output = self.root / "shot.jpg"
        self.parser = argparse.ArgumentParser()
        op.add_commands(self.parser.add_subparsers(dest="action"))
        self.stdout = StringIO()
        self.https = self.enter_mock("host.operator_client.http.client.HTTPSConnection")
        self.connection = self.https.return_value
        self.enter_mock("host.operator_client.ssl.create_default_context")

    def enter_mock(self, name):
        mock = patch(name)
        self.addCleanup(mock.stop)
        return mock.start()

    def commands(self):
        return [call.args[:3] for call in self.connection.request.call_args_list]

    def invoke(self, *argv):
        args = self.parser.parse_args([*argv, "--config", str(self.config), "-o", str(self.output)])
        with redirect_stdout(self.stdout):
            op.run(args)

    def test_input_one_post(self):
        self.connection.getresponse.side_effect = [Response(STATUS), Response(JPEG)]
        with patch.object(op, "_vision", side_effect=AssertionError("No reference supplied")):
            self.invoke("step", "right", "a", "--ms", "80", "--left", "-14000", "0", "--settle", "0")
        self.https.assert_called_once()
        self.assertEqual(self.commands(), [("GET", "/v1/status", None),
                                           ("POST", "/v1/step", b"16385 -14000 0 0 0 80 0")])
        headers = self.connection.request.call_args.args[3]
        self.assertEqual(headers["Authorization"], "Bearer test")
        self.assertEqual(headers["X-NXB-Session"], SESSION)
        self.assertEqual(self.output.read_bytes(), JPEG)
        result = json.loads(self.stdout.getvalue())
        self.assertTrue(result["ok"])
        self.assertIn("step_ms", result["steps"][0])
        self.assertNotIn("recognize_ms", result["steps"][0])

    def test_input_validation_and_screenshot(self):
        for kwargs in (dict(ms=11), dict(ms=True), dict(settle=-1), dict(settle=1501),
                       dict(left=[32768, 1]), dict(right=[1, 2, 3])):
            with self.assertRaises(ValueError):
                op._encode(["A"], **kwargs)
        for bad in (["+"], ["home"], "A", [1]):
            with self.assertRaises(ValueError):
                op._encode(bad)
        self.connection.getresponse.side_effect = [Response(STATUS), Response(JPEG)]
        self.invoke("step")
        self.assertEqual(self.commands()[-1], ("POST", "/v1/step", b"0 0 0 0 0 0 0"))
        with self.assertRaises(FileExistsError):
            self.invoke("step", "A")
        self.https.assert_called_once()

    def test_batch_single_request_and_preview(self):
        self.connection.getresponse.side_effect = [Response(FAST), Response(JPEG)]
        self.invoke("step", "--preview", "--sequence", "RIGHT", "right", "ZL+ZR",
                    "--ms", "60", "--gap", "40", "--settle", "0")
        self.assertEqual(self.commands(), [
            ("GET", "/v1/status", None),
            ("POST", "/v1/step", b"v2 1 0 40 3 16384 0 0 0 0 60 16384 0 0 0 0 60 768 0 0 0 0 60")])
        self.assertEqual(op._encode(preview=True), op.PREVIEW)
        self.assertEqual(op._encode(left=(-1000, 2300), preview=True), b"v2 1 100 0 1 0 -1000 2300 0 0 120")
        self.assertEqual(op._encode(sequence=["LEFT", "RIGHT"]), b"v2 0 100 60 2 4096 0 0 0 0 120 16384 0 0 0 0 120")
        self.assertEqual(self.output.read_bytes(), JPEG)

    def test_invalid_sequence(self):
        for params in (dict(sequence=[]), dict(sequence="RIGHT"), dict(sequence=[1]), dict(sequence=[""]),
                       dict(sequence=["A++B"]), dict(sequence=["HOME"]), dict(sequence=["A"] * 9),
                       dict(sequence=["A"], buttons=["X"]), dict(sequence=["A"], left=(1, 2)),
                       dict(gap=40), dict(preview=1), dict(sequence=["A", "B"], gap=True),
                       dict(sequence=["A", "B"], gap=39), dict(sequence=["A", "B"], gap=501),
                       dict(sequence=["A", "B", "X"], ms=1500)):
            with self.subTest(params=params), self.assertRaises(ValueError):
                op._encode(**params)
        op._encode(sequence=["A", "B"], ms=1500, gap=500, settle=1000)
        with self.assertRaises(ValueError):
            op._encode(sequence=["A", "B"], ms=1500, gap=500, settle=1001)

    def test_watch_refresh_and_exclusive_output(self):
        final = b"\xff\xd8final\xff\xd9"
        self.connection.getresponse.side_effect = [Response(FAST), Response(JPEG), Response(final)]
        with patch.object(op, "time") as clock:
            clock.perf_counter.return_value = 0
            def sleep(seconds):
                clock.perf_counter.return_value += seconds
            clock.sleep.side_effect = sleep
            self.invoke("watch", "--seconds", "1", "--interval-ms", "500")
        self.assertEqual(self.output.read_bytes(), final)
        self.assertEqual([item[2] for item in self.commands()], [None, op.PREVIEW, op.PREVIEW])
        self.assertEqual(json.loads(self.stdout.getvalue())["frames"], 2)
        self.assertEqual(set(self.root.iterdir()), {self.config, self.output})
        with self.assertRaises(FileExistsError):
            self.invoke("watch")
        self.https.assert_called_once()

    def test_watch_bounds_and_session_change(self):
        for args in (("--seconds", "0"), ("--seconds", "61"), ("--interval-ms", "99"),
                     ("--interval-ms", "2001")):
            with self.assertRaises(ValueError):
                self.invoke("watch", *args)
        self.https.assert_not_called()
        self.connection.getresponse.side_effect = [
            Response(FAST), Response(JPEG), Response({"error":"session_changed"}, 409)]
        with self.assertRaisesRegex(op.RelayError, "session_changed"):
            self.invoke("watch", "--interval-ms", "100")
        self.assertEqual(self.output.read_bytes(), JPEG)
        self.assertEqual(set(self.root.iterdir()), {self.config, self.output})

    def test_reject_unsupported_features_before_any_input(self):
        for status, args in ((STATUS, ["step", "RIGHT", "--preview"]),
                             (STATUS, ["watch"]),
                             (dict(STATUS, features=["step", "native_step", "preview"]),
                              ["step", "--sequence", "RIGHT", "RIGHT"])):
            self.connection.request.reset_mock()
            self.connection.getresponse.return_value = Response(status)
            with self.assertRaisesRegex(RuntimeError, "0.0.12"):
                self.invoke(*args)
            self.assertEqual(self.commands(), [("GET", "/v1/status", None)])

    def test_no_input_on_unsupported_offline_or_redirect(self):
        for response in (Response({"online": True}), Response(dict(STATUS, online=False)),
                         Response(dict(STATUS, session="??")), Response({}, 307)):
            self.connection.request.reset_mock()
            self.connection.getresponse.return_value = response
            with self.assertRaises(RuntimeError):
                self.invoke("step", "A")
            self.assertEqual(self.commands(), [("GET", "/v1/status", None)])

    def test_no_replay_on_failure(self):
        for reply in (TimeoutError("lost"), Response({"error": "session_changed"}, 409),
                      Response(b"invalid"), Response(JPEG * 80000)):
            self.connection.request.reset_mock()
            self.connection.getresponse.side_effect = [Response(STATUS), reply]
            with self.assertRaises(RuntimeError):
                self.invoke("step", "A")
            self.assertEqual(len(self.commands()), 2)
            self.assertFalse(self.output.exists())

    def checked_step(self, *replies):
        reference = self.root / "loaded.jpg"
        reference.write_bytes(JPEG)
        self.connection.getresponse.side_effect = [Response(STATUS), *replies]
        vision = self.enter_mock("host.operator_client._vision").return_value
        vision.Matcher.return_value.match.side_effect = lambda jpeg: {
            "label": "loaded.jpg" if jpeg == JPEG else None}
        return ["A", "--expect", str(reference), "--wait-ms", "350"]

    def test_wait_rechecks_only_screenshots(self):
        frames = (Response({"error": "capture_failed"}, 502), Response(b"\xff\xd8loading\xff\xd9"),
                  Response(JPEG))
        args = self.checked_step(*frames)
        with patch.object(op, "RECHECK_INTERVAL", 0):
            self.invoke("step", *args)
        self.assertEqual([item[2] for item in self.commands()],
                         [None, b"1 0 0 0 0 120 100", op.SCREENSHOT, op.SCREENSHOT])
        result = json.loads(self.stdout.getvalue())
        self.assertTrue(result["ok"])
        self.assertEqual(result["http_requests"], 4)
        self.assertEqual(result["steps"][0]["capture_failures"], 1)
        self.assertEqual(result["steps"][0]["requests"], 3)
        self.assertEqual(self.output.read_bytes(), JPEG)

    def test_preview_wait_does_not_reissue_keys(self):
        args = self.checked_step()
        self.connection.getresponse.side_effect = [
            Response(FAST), Response({"error":"capture_failed"}, 502), Response(JPEG)]
        with patch.object(op, "RECHECK_INTERVAL", 0):
            self.invoke("step", *args, "--preview")
        self.assertEqual([item[2] for item in self.commands()],
                         [None, b"v2 1 100 0 1 1 0 0 0 0 120", op.PREVIEW])

    def test_wait_stops_on_session_change(self):
        loading = b"\xff\xd8loading\xff\xd9"
        args = self.checked_step(Response(loading), Response({"error": "session_changed"}, 409))
        with patch.object(op, "RECHECK_INTERVAL", 0):
            with self.assertRaisesRegex(op.RelayError, "session_changed"):
                self.invoke("step", *args)
        self.assertEqual(self.output.read_bytes(), loading)
        self.assertEqual(len(self.commands()), 3)

    def test_wait_expiry_preserves_last_frame(self):
        last = b"\xff\xd8second\xff\xd9"
        args = self.checked_step(Response(b"\xff\xd8first\xff\xd9"), Response(last))
        with patch.object(op, "time") as clock:
            clock.perf_counter.return_value = 0
            clock.sleep.side_effect = lambda t: setattr(clock.perf_counter, "return_value", t)
            with self.assertRaises(SystemExit):
                self.invoke("step", *args)
            clock.sleep.assert_called_once_with(0.2)
        result = json.loads(self.stdout.getvalue())
        self.assertFalse(result["ok"])
        self.assertEqual(result["steps"][0]["elapsed_ms"], 200.0)
        self.assertEqual(self.output.read_bytes(), last)
        self.assertEqual(self.commands()[-1][2], op.SCREENSHOT)

    def test_wait_requires_reference_and_valid_duration(self):
        with self.assertRaises(ValueError):
            self.invoke("step", "--wait-ms", "300")
        ref = self.root / "sample.jpg"
        ref.write_bytes(JPEG)
        for invalid in ("-1", "30001"):
            with self.assertRaises(ValueError):
                self.invoke("step", "--expect", str(ref), "--wait-ms", invalid)
        self.https.assert_not_called()

    def plan(self):
        self.output = self.root / "captures"
        plan = self.root / "plan.json"
        plan.write_text(json.dumps(dict(
            references={"first": "first.jpg", "second": "second.jpg"},
            region="1,2,100,80",
            steps=[{"expect": "first"}, {"buttons": ["RIGHT"], "expect": "second"},
                   {"buttons": ["LEFT"], "expect": "first"}])))
        return plan

    def test_preflight_late_error(self):
        plan = self.plan()
        for name in ("first.jpg", "second.jpg"):
            (self.root / name).write_bytes(JPEG)
        data = json.loads(plan.read_text())
        data["steps"][-1]["butons"] = ["A"]
        plan.write_text(json.dumps(data))
        with patch.object(op, "_vision") as vision:
            vision.return_value.parse_region.return_value = (1, 2, 100, 80)
            with self.assertRaises(ValueError):
                self.invoke("flow", str(plan))
        self.https.assert_not_called()

    def test_stop_on_mismatch(self):
        for name in ("first.jpg", "second.jpg"):
            (self.root / name).write_bytes(JPEG)
        self.connection.getresponse.side_effect = [Response(STATUS), Response(JPEG), Response(JPEG)]
        with patch.object(op, "_vision") as vision:
            module = vision.return_value
            module.parse_region.return_value = (1, 2, 100, 80)
            module.Matcher.return_value.match.side_effect = [
                dict(label="first", score=1.0), dict(label=None, score=0.83)]
            with self.assertRaises(SystemExit) as stop:
                self.invoke("flow", str(self.plan()))
            self.assertEqual(stop.exception.code, 1)
            module.Matcher.assert_called_once_with({"first": JPEG, "second": JPEG}, (1, 2, 100, 80), 0.9)
        result = json.loads(self.stdout.getvalue())
        self.assertFalse(result["ok"])
        self.assertIn("recognize_ms", result["steps"][-1])
        self.assertEqual(len(self.commands()), 3)
        self.assertEqual((self.output / "002.jpg").read_bytes(), JPEG)
        self.assertFalse((self.output / "003.jpg").exists())

    def test_flow_matches_all_using_real_recognizer(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("Reference matching requires Pillow")
        for name, color in (("first", "red"), ("second", "blue")):
            Image.new("RGB", (1280, 720), color).save(self.root / f"{name}.jpg")
        first = (self.root / "first.jpg").read_bytes()
        second = (self.root / "second.jpg").read_bytes()
        plan = self.plan()
        data = json.loads(plan.read_text())
        data["steps"][1]["wait_ms"] = 3000
        plan.write_text(json.dumps(data))
        self.connection.getresponse.side_effect = [
            Response(STATUS), Response(first), Response(first), Response(second), Response(first)]
        with patch.object(op, "RECHECK_INTERVAL", 0):
            self.invoke("flow", str(plan))
        self.assertTrue(json.loads(self.stdout.getvalue())["ok"])
        self.assertEqual([item[2] for item in self.commands()],
                         [None, op.SCREENSHOT, b"16384 0 0 0 0 120 100",
                          op.SCREENSHOT, b"4096 0 0 0 0 120 100"])
        self.https.assert_called_once()
        self.assertEqual((self.output / "003.jpg").read_bytes(), first)

    def test_flow_support_preflight_and_per_step_override(self):
        plan = self.plan()
        for name in ("first.jpg", "second.jpg"):
            (self.root / name).write_bytes(JPEG)
        data = json.loads(plan.read_text())
        data.update(preview=True, steps=[
            dict(expect="first", preview=False),
            dict(sequence=["RIGHT", "LEFT"], ms=55, gap=50, settle=5, expect="first")])
        plan.write_text(json.dumps(data))
        with patch.object(op, "_vision") as vision:
            module = vision.return_value
            module.parse_region.return_value = (1, 2, 100, 80)
            module.Matcher.return_value.match.return_value = dict(label="first", score=1)
            self.connection.getresponse.return_value = Response(STATUS)
            with self.assertRaisesRegex(RuntimeError, "0.0.12"):
                self.invoke("flow", str(plan))
            self.assertEqual(self.commands(), [("GET", "/v1/status", None)])
            self.connection.request.reset_mock()
            self.connection.getresponse.side_effect = [Response(FAST), Response(JPEG), Response(JPEG)]
            self.invoke("flow", str(plan))
            self.assertEqual([item[2] for item in self.commands()],
                             [None, op.SCREENSHOT, b"v2 1 5 50 2 16384 0 0 0 0 55 4096 0 0 0 0 55"])
