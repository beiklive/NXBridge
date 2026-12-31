"""One HTTPS connection and one device session for a sequence of checked steps."""
from collections.abc import Callable
from dataclasses import dataclass
import http.client
import json
import os
from pathlib import Path
import ssl
import tempfile
import time
from urllib.parse import urlsplit

if __package__:
    from . import nx
else:
    import nx


SCREENSHOT = b"0 0 0 0 0 0 0"
PREVIEW = b"v2 1 0 0 0"
RECHECK_INTERVAL = 0.2


class RelayError(RuntimeError):
    def __init__(self, status, detail):
        self.status, self.detail = status, detail
        super().__init__(f"HTTP {status} {detail}")


class Client:
    """Bind once on entry. Never replay a POST, including after transport errors."""
    def __init__(self, config, directory=Path("private")):
        url = urlsplit(nx.origin(config["origin"]))
        ca = directory / "bridge-ca.pem" if config.get("custom_ca") else None
        self.connection = http.client.HTTPSConnection(
            url.hostname, url.port, timeout=24, context=ssl.create_default_context(cafile=ca))
        self.headers = {"Authorization": "Bearer " + config["operator"]}
        self.session = None
        self.features = []

    def _request(self, method, path, body=None):
        try:
            self.connection.request(method, path, body, self.headers)
            with self.connection.getresponse() as response:
                if response.status != 200:
                    try:
                        detail = json.loads(response.read(1024)).get("error")
                    except (ValueError, AttributeError):
                        detail = None
                    raise RelayError(response.status, detail or response.reason)
                data = response.read(nx.MAX_JPEG + 1)
                if response.length or len(data) > nx.MAX_JPEG:
                    raise RuntimeError("Invalid relay response length")
                if body is not None and (response.headers.get_content_type() != "image/jpeg"
                                         or len(data) < 5 or data[:2] != b"\xff\xd8"
                                         or data[-2:] != b"\xff\xd9"):
                    raise RuntimeError("Invalid step image")
                return data
        except (http.client.HTTPException, OSError) as exc:
            if body is None:
                raise RuntimeError(f"Cannot get relay status. {exc}") from exc
            raise RuntimeError(f"Step outcome unknown. Check status before retrying. {exc}") from exc

    def __enter__(self):
        try:
            status = json.loads(self._request("GET", "/v1/status"))
            features = status.get("features") if isinstance(status, dict) else None
            if not isinstance(features, list) or "step" not in features:
                raise RuntimeError("Upgrade the NXBridge relay to 0.0.11 for step and flow")
            session = status.get("session")
            if status.get("online") is not True or not isinstance(session, str) or not nx.HEX.fullmatch(session):
                raise RuntimeError("No active NXBridge device session")
            self.session = session
            self.features = features
            self.headers["X-NXB-Session"] = session
            self.headers["Content-Type"] = "text/plain"
            return self
        except BaseException:
            self.connection.close()
            raise

    def __exit__(self, *args):
        self.session = None
        self.connection.close()

    def check_support(self, body):
        if body.startswith(b"v2 "):
            _, preview, _, _, count, *_ = body.split()
            required = ["native_step"]
            if preview == b"1":
                required.append("preview")
            if int(count) > 1:
                required.append("batch")
            for feature in required:
                if feature not in self.features:
                    raise RuntimeError(f"Current session lacks {feature}. Update device and relay to 0.0.12")

    def step(self, body):
        if not self.session:
            raise RuntimeError("Device session required")
        self.check_support(body)
        return self._request("POST", "/v1/step", body)


def _vision():
    try:
        if __package__:
            from . import recognize
        else:
            import recognize
        return recognize
    except ImportError as exc:
        raise RuntimeError("Reference matching requires host/recognize.py and Pillow") from exc


def _mask(buttons):
    if not isinstance(buttons, (list, tuple)) or any(
            not isinstance(b, str) or b.upper() not in nx.BUTTONS for b in buttons):
        raise ValueError("Expected a list of known button names")
    return sum(nx.BUTTONS[b] for b in {b.upper() for b in buttons})


def _encode(buttons=(), left=(0, 0), right=(0, 0), ms=None, settle=None,
            preview=False, sequence=None, gap=None):
    if type(preview) is not bool:
        raise ValueError("preview must be true or false")
    if any(not isinstance(stick, (list, tuple)) or len(stick) != 2
           or any(type(v) is not int for v in stick) for stick in (left, right)):
        raise ValueError("Each stick requires two integer axes")
    mask = _mask(buttons)
    if sequence is not None:
        if (mask or any(left) or any(right) or not isinstance(sequence, list)
                or not 1 <= len(sequence) <= 8 or any(not isinstance(k, str) for k in sequence)):
            raise ValueError("Use 1 to 8 sequence entries without separate buttons or sticks")
        pads = [(_mask(chord.split("+")), 0, 0, 0, 0) for chord in sequence]
    elif mask or any(left) or any(right):
        pads = [(mask, *left, *right)]
    else:
        pads = []
    if len(pads) > 1:
        gap = 60 if gap is None else gap
        if type(gap) is not int or not 40 <= gap <= 500:
            raise ValueError("Expected integer gap in 40..500 ms")
    elif gap is not None:
        raise ValueError("gap requires at least two sequence entries")
    if not pads:
        if ms is not None or settle is not None:
            raise ValueError("Timing options require an input")
        return PREVIEW if preview else SCREENSHOT
    ms = 120 if ms is None else ms
    settle = 100 if settle is None else settle
    if type(ms) is not int or type(settle) is not int or not 0 <= settle <= 1500:
        raise ValueError("Expected integer timings and settle in 0..1500 ms")
    gap = gap or 0
    if ms * len(pads) + gap * (len(pads) - 1) + settle > 4500:
        raise ValueError("Total input, gaps and settle must fit in 4500 ms")
    values = " ".join(nx.input_args(" ".join(map(str, (*pad, ms))).encode()) for pad in pads)
    if len(pads) == 1 and not preview:
        return f"{values} {settle}".encode("ascii")
    return f"v2 {int(preview)} {settle} {gap} {len(pads)} {values}".encode("ascii")


@dataclass
class Step:
    body: bytes
    path: Path
    expect: str | None
    match: Callable[[bytes], dict] | None
    wait_ms: int


def _prepare(args):
    if args.action == "step":
        if args.expect is None and any(v is not None for v in (args.region, args.threshold, args.wait_ms)):
            raise ValueError("--region, --threshold and --wait-ms require --expect")
        plan = dict(references={args.expect.name: args.expect} if args.expect else {},
                    steps=[dict(buttons=args.buttons, left=args.left, right=args.right,
                                ms=args.ms, settle=args.settle,
                                sequence=args.sequence, gap=args.gap, preview=args.preview,
                                wait_ms=args.wait_ms or 0,
                                expect=args.expect.name if args.expect else None)])
        if args.region is not None:
            plan["region"] = args.region
        if args.threshold is not None:
            plan["threshold"] = args.threshold
        base = Path()
    else:
        plan = json.loads(args.plan.read_text(encoding="utf-8-sig"))
        base = args.plan.parent
        if (not isinstance(plan, dict) or plan.keys() - {"steps", "references", "region", "threshold", "preview"}
                or type(plan.get("preview", False)) is not bool
                or not isinstance(plan.get("references"), dict) or not plan["references"]
                or not isinstance(plan.get("steps"), list) or not plan["steps"]
                or any(not k or not isinstance(v, str) for k, v in plan["references"].items())):
            raise ValueError("Expected a flow with named references and a nonempty steps list")
    references = {k: (base / f).read_bytes() for k, f in plan["references"].items()}
    steps, matchers = [], {}
    for index, action in enumerate(plan["steps"], 1):
        if not isinstance(action, dict):
            raise ValueError(f"Invalid step {index}")
        fields = action.copy()
        label = fields.pop("expect", None)
        if references and (not isinstance(label, str) or label not in references):
            raise ValueError(f"Step {index} requires expect naming a reference")
        region = fields.pop("region", plan.get("region"))
        if region is not None:
            if not isinstance(region, str):
                raise ValueError("Region must be x,y,width,height")
            region = _vision().parse_region(region)
        threshold = fields.pop("threshold", plan.get("threshold", 0.90))
        if type(threshold) not in (int, float) or not 0 <= threshold <= 1:
            raise ValueError("Threshold must be in 0..1")
        wait_ms = fields.pop("wait_ms", 0)
        if type(wait_ms) is not int or not 0 <= wait_ms <= 30000:
            raise ValueError("wait_ms must be an integer in 0..30000")
        if fields.keys() - {"buttons", "left", "right", "ms", "settle", "preview", "sequence", "gap"}:
            raise ValueError(f"Unknown field in step {index}")
        fields.setdefault("preview", plan.get("preview", args.preview))
        output = args.output if args.action == "step" else args.output / f"{index:03d}.jpg"
        if output.exists() or output.is_symlink():
            raise FileExistsError(output)
        body = _encode(**fields)
        # Decode each set of reference crops once before sending controller input.
        key = region, threshold
        match = None
        if references:
            if key not in matchers:
                matchers[key] = _vision().Matcher(references, region, threshold)
            if fields["preview"]:
                matchers[key].prepare_preview()
            match = matchers[key].match
        steps.append(Step(body, output, label, match, wait_ms))
    steps[0].path.parent.mkdir(parents=True, exist_ok=True)
    return steps


def add_commands(sub):
    step = sub.add_parser("step", help="Send optional controls and receive one screenshot")
    step.add_argument("buttons", nargs="*", type=str.upper, metavar="BUTTON")
    step.add_argument("--sequence", nargs="+", metavar="CHORD",
                      help="Send 1..8 presses with one final screenshot, e.g. RIGHT RIGHT ZL+ZR")
    step.add_argument("--gap", type=int, help="Release time between presses in ms (40..500, default 60)")
    step.add_argument("--left", nargs=2, type=int, default=[0, 0], metavar=("X", "Y"))
    step.add_argument("--right", nargs=2, type=int, default=[0, 0], metavar=("X", "Y"))
    step.add_argument("--ms", type=int, help="Input duration in ms (default 120)")
    step.add_argument("--settle", type=int, help="Delay after release in ms (default 100)")
    step.add_argument("--expect", type=Path, help="Expected screenshot after the action")
    step.add_argument("--wait-ms", type=int, help="Recheck screenshots until expected, 0..30000 ms")
    step.add_argument("--region", help="Compare only x,y,width,height")
    step.add_argument("--threshold", type=float, help="Minimum match score (default 0.90)")
    flow = sub.add_parser("flow", help="Run a JSON plan until a screen fails to match")
    flow.add_argument("plan", type=Path)
    watch = sub.add_parser("watch", help="Refresh a new JPEG file with the latest 320x180 preview")
    watch.add_argument("--seconds", type=int, default=5, help="Duration in seconds (1..60, default 5)")
    watch.add_argument("--interval-ms", type=int, default=150,
                       help="Minimum time between requests (100..2000 ms, default 150)")
    for cmd in (step, flow, watch):
        if cmd is not watch:
            cmd.add_argument("--preview", action="store_true", help="Request 320x180 previews")
        cmd.add_argument("--config", type=Path, default=Path("private/operator.json"))
        cmd.add_argument("-o", "--output", required=True, type=Path,
                         help="Screenshot directory" if cmd is flow else "New JPEG file")


def _ms(start):
    return round((time.perf_counter() - start) * 1000, 2)


def _recheck(sent, deadline):
    now = time.perf_counter()
    next_check = sent + RECHECK_INTERVAL
    if max(now, next_check) >= deadline:
        return False
    if next_check > now:
        time.sleep(next_check - now)
    return time.perf_counter() < deadline


def _request_frame(client, step, record, sent):
    # A failed capture can mean that the input was applied while the
    # display was changing. Only the first request can contain input.
    body = step.body
    if record["requests"]:
        body = PREVIEW if body.startswith(b"v2 1 ") else SCREENSHOT
    record["requests"] += 1
    try:
        return client.step(body)
    finally:
        record["step_ms"] = round(record["step_ms"] + _ms(sent), 2)


def _execute(client, step, record):
    started = time.perf_counter()
    deadline = started + step.wait_ms / 1000
    record.update(requests=0, step_ms=0)
    if step.match:
        record.update(expect=step.expect, recognize_ms=0)
    latest = None
    try:
        while True:
            sent = time.perf_counter()
            try:
                latest = _request_frame(client, step, record, sent)
            except RelayError as exc:
                if (exc.status, exc.detail) != (502, "capture_failed"):
                    raise
                record["capture_failures"] = record.get("capture_failures", 0) + 1
                if not _recheck(sent, deadline):
                    raise
                continue
            if not step.match:
                return True
            comparing = time.perf_counter()
            match = step.match(latest)
            record["recognize_ms"] = round(record["recognize_ms"] + _ms(comparing), 2)
            record["match"] = match
            if match["label"] == step.expect:
                return True
            if not _recheck(sent, deadline):
                return False
    finally:
        if latest is not None:
            with step.path.open("xb") as f:
                f.write(latest)
            record.update(image=str(step.path), bytes=len(latest))
        record["elapsed_ms"] = _ms(started)


def _watch(args, config):
    if not 1 <= args.seconds <= 60 or not 100 <= args.interval_ms <= 2000:
        raise ValueError("Expected 1..60 seconds and interval in 100..2000 ms")
    output = args.output
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with Client(config, args.config.parent) as client, tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        client.check_support(PREVIEW)
        pending = Path(tmp) / "frame.jpg"
        count = transferred = 0
        start = time.perf_counter()
        deadline = start + args.seconds
        while time.perf_counter() < deadline:
            sent = time.perf_counter()
            frame = client.step(PREVIEW)
            if count == 0:
                with output.open("xb") as file:
                    file.write(frame)
            else:
                # Publish whole frames, and stop if someone else replaced the output.
                pending.write_bytes(frame)
                current = output.stat(follow_symlinks=False)
                if not os.path.samestat(previous, current) or previous.st_mtime_ns != current.st_mtime_ns:
                    raise FileExistsError(output)
                pending.replace(output)
            previous = output.stat(follow_symlinks=False)
            count += 1
            transferred += len(frame)
            delay = min(deadline, sent + args.interval_ms / 1000) - time.perf_counter()
            if delay > 0:
                time.sleep(delay)
        elapsed = time.perf_counter() - start
        print(json.dumps(dict(ok=True, frames=count, image=str(output), bytes=transferred,
                              fps=round(count / elapsed, 2), elapsed_ms=round(elapsed * 1000, 2)),
                         ensure_ascii=False))


def run(args):
    started = time.perf_counter()
    config = json.loads(args.config.read_text(encoding="ascii"))
    if args.action == "watch":
        return _watch(args, config)
    steps = _prepare(args)
    result = {"ok": False, "prepare_ms": _ms(started), "steps": []}
    connecting = time.perf_counter()
    with Client(config, args.config.parent) as client:
        result.update(session=client.session, connect_ms=_ms(connecting))
        try:
            # Avoid launching the first step of a plan the paired device cannot finish.
            for step in steps:
                client.check_support(step.body)
            for step in steps:
                record = {}
                result["steps"].append(record)
                if not _execute(client, step, record):
                    break
            else:
                result["ok"] = True
        except (ValueError, OSError, RuntimeError) as exc:
            result["error"] = str(exc)
            raise
        finally:
            result["http_requests"] = 1 + sum(r["requests"] for r in result["steps"])
            result["total_ms"] = _ms(started)
            print(json.dumps(result, ensure_ascii=False))
    if not result["ok"]:
        raise SystemExit(1)
