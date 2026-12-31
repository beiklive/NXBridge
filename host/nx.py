"""NXBridge paired relay for NRO and locally enabled background tests."""
import argparse
import hashlib
from ipaddress import IPv4Address
import json
import re
import secrets
import ssl
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import Request, build_opener, HTTPRedirectHandler, HTTPSHandler, ProxyHandler

HEX = re.compile("[0-9a-f]{16}")
LIVE = 10
LIFETIME = 15
RELOAD_WAIT = 120
VERSION = r"(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}"
MAX_BODY = 16384
MAX_JPEG = 512 * 1024
POLL_WAIT = 1.1


def log_name(name):
    match=re.fullmatch(r"(?:([a-zA-Z0-9_-][a-zA-Z0-9_.-]{0,95})/)?([a-zA-Z0-9_-][a-zA-Z0-9_.-]{0,95})\.log(?:\.previous)?",name)
    return bool(match and ".." not in name and "./" not in name and
                (match[1] or match[2].lower()!="migration"))


def log_request(body):
    if body==b"wolog list\n":
        return True
    match=re.fullmatch(rb"wolog (read|hash) ([A-Za-z0-9_./-]{1,206}) ([0-9]{1,7})(?: ([0-9]{1,7}))?\n",body)
    if not match or not log_name(match[2].decode("ascii")):
        return False
    if match[1]==b"hash":
        return not match[4] and int(match[3])<=2097152
    return bool(match[4] and int(match[4])<=65536 and int(match[3])+int(match[4])<=2097152)


def can_log(report):
    return report.get("wolog")==1 and (
        (report["scope"]=="sysmodule" and report.get("armed") and report.get("remaining")!=0)
        or (report["scope"]=="foreground_nro" and report.get("workspace")==1 and not report.get("target")))
HTTPS_PORT = 9444
BUTTONS = {b: 1 << i for i, b in enumerate(
    "A B X Y L3 R3 L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN".split())}


def read_manifest(path):
    # The device independently verifies the Ed25519 signature and NRO metadata.
    with path.open("rb") as f:
        text = f.read(321).decode("ascii")
    fields = re.fullmatch(rf"NXBridge ({VERSION}) ([1-9][0-9]{{0,7}}) ([0-9a-f]{{64}}) [0-9a-f]{{128}}", text)
    if not fields or len(fields[1]) >= 16 or not 0x4000 <= int(fields[2]) <= 16 << 20:
        raise ValueError("Invalid NXBridge manifest")
    return fields[1], int(fields[2]), fields[3]


def release_matches(directory, version, sha):
    if not directory:
        return False
    manifest, nro = directory / "manifest.txt", directory / "NXBridge.nro"
    try:
        if any(p.is_symlink() or not p.is_file() for p in (manifest, nro)):
            return False
        if read_manifest(manifest) != (version, nro.stat().st_size, sha):
            return False
        digest = hashlib.sha256()
        with nro.open("rb") as f:
            for chunk in iter(lambda: f.read(65536), b""):
                digest.update(chunk)
        return digest.hexdigest() == sha
    except (OSError, ValueError):
        return False


def can_upgrade(report, protocol):
    return protocol == 2 and report["scope"] == "foreground_nro" and report.get("remote_update") is True


def input_args(body, extended=True):
    """Validate and canonicalize four signed axes, the Npad mask and duration."""
    if not re.fullmatch(rb"[0-9]{1,5}( -?[0-9]{1,5}){4} [0-9]{1,4}", body):
        raise ValueError("Expected mask lx ly rx ry ms")
    mask, *axes, ms = map(int, body.split())
    if (mask & ~(0xffff if extended else 0xf3ff) or any(abs(x) > 32767 for x in axes) or not 40 <= ms <= 1500
            or not (mask or any(axes))):
        raise ValueError("Invalid controls or duration")
    return " ".join(map(str, [mask, *axes, ms]))


def step_args(body, extended=True):
    if body == b"0 0 0 0 0 0 0":
        return "screenshot", "", 0
    pad, _, delay = body.rpartition(b" ")
    if not re.fullmatch(rb"[0-9]{1,4}", delay) or int(delay) > 1500:
        raise ValueError("Expected settle time in 0..1500 ms")
    return "input", input_args(pad,extended), int(delay) / 1000


def native_step_args(body, extended=True):
    """Only send a batch to a device that can execute it as one job."""
    if not body.startswith(b"v2 "):
        kind, pad, delay = step_args(body,extended)
        return f"0 {round(delay * 1000)} 0 1 {pad}" if kind == "input" else "0 0 0 0"
    parts = body[3:].split(b" ")
    if len(parts) < 4 or not all(re.fullmatch(rb"[0-9]{1,4}", v) for v in parts[:4]):
        raise ValueError("Missing step parameters")
    preview, settle, gap, count = map(int, parts[:4])
    if (preview > 1 or settle > 1500 or count > 8 or len(parts) != 4 + 6 * count
            or (not count and settle) or (gap != 0 if count < 2 else not 40 <= gap <= 500)):
        raise ValueError("Invalid step parameters")
    pads = [input_args(b" ".join(parts[i:i+6]),extended) for i in range(4, len(parts), 6)]
    if sum(int(pad.split()[-1]) for pad in pads) + settle + gap * (count-1) > 4500:
        raise ValueError("Step too long")
    return " ".join([str(preview), str(settle), str(gap), str(count), *pads])


def observed_report(report, value):
    """Publish only readback fields alongside a frame, never session or gate changes."""
    if len(value) > 256:
        raise ValueError()
    data = json.loads(value)
    if not isinstance(data, dict):
        raise ValueError()
    axes = data.get("axes")
    if (not isinstance(axes, list) or len(axes) != 4 or
            any(type(n) is not int or abs(n) > 32767 for n in axes) or
            type(data.get("buttons")) is not int or
            data["buttons"] & ~(0xffff if report.get("extended_pad")==1 else 0xf3ff) or
            type(data.get("count")) is not int or data["count"] < 0):
        raise ValueError()
    fields = {"axes", "buttons", "count"}
    name = "hid"
    if report["scope"] == "foreground_nro" and not report.get("target"):
        name = "board"
        fields.update(("visible", "cell", "marked"))
        if (type(data.get("visible")) is not bool or type(data.get("cell")) is not int or
                not 1 <= data["cell"] <= 15 or type(data.get("marked")) is not int or
                not 0 <= data["marked"] < 32768):
            raise ValueError()
    if set(data) != fields:
        raise ValueError()
    return dict(report, **{name: data})


def origin(text):
    url = urlsplit(text)
    if (not re.fullmatch(r"https://[A-Za-z0-9.-]{1,48}(:[0-9]{1,5})?", text)
            or len(url.netloc) > 48 or not url.hostname or url.hostname.strip(".") != url.hostname
            or ".." in url.hostname or url.port == 0):
        raise ValueError("Expected https://host[:port] without a path (max 48 chars after https://)")
    return text


def init(directory, server, ca=None):
    if not server.startswith("https://"):
        address, separator, port = server.partition(":")
        server = f"https://{IPv4Address(address)}:{port if separator else HTTPS_PORT}"
    url = origin(server)
    ca_file = "bridge-ca.pem"
    if ca:
        pem = ca.read_text(encoding="ascii")
        if pem.count("-----BEGIN ") != 1 or "PRIVATE KEY" in pem:
            raise ValueError("Expected one CA certificate")
        ssl.create_default_context(cadata=pem)
    directory.mkdir(mode=0o700, parents=True, exist_ok=False)
    tokens = {role: secrets.token_hex(32) for role in ("device", "operator")}
    files = {
        "remote.conf": url + "\n" + tokens["device"] + "\n",
        "relay.json": json.dumps(tokens),
        "operator.json": json.dumps({"origin": url, "operator": tokens["operator"], "custom_ca": bool(ca)}),
    }
    if ca:
        files["remote.conf"] += f"ca={ca_file}\n"
        files[ca_file] = pem
    for name, data in files.items():
        path = directory / name
        path.write_bytes(data.encode("ascii"))
        path.chmod(0o600)


class Relay:
    """One paired development device. Hold only its latest report in RAM."""
    def __init__(self, credentials, releases=None):
        self.tokens = {role: credentials[role] for role in ("device", "operator")}
        if len(set(self.tokens.values())) != 2 or not all(
                re.fullmatch("[a-f0-9]{64}", v) for v in self.tokens.values()):
            raise ValueError("Invalid relay credentials")
        self.lock = threading.Condition()
        self.step_id = None
        self.settle = self.ready_at = 0
        self.input_sent = False
        self.session = None
        self.last = self.report = self.pending = self.completed = None
        self.deadline = 0
        self.releases = releases
        self.ota = {}
        self.upgrade = None
        self.protocol = 1
        self.native = False
        self.ack_only = False
        self.kind = self.params = self.result = ""
        self.frame = None
        self.frame_expiry = 0
        self.receipt = None

    def _work(self, body):
        if not self.report or self.protocol!=2:
            return 409, {"error":"workspace_unavailable"}
        if body.startswith(b"wolog "):
            if not can_log(self.report):
                return 409, {"error":"wolog_unavailable"}
            if not log_request(body):
                return 400, {"error":"invalid_log_request"}
        elif self.report["scope"]=="sysmodule":
            if not (self.report.get("armed") and self.report.get("system_keys")==1
                    and body in (b"home\n",b"capture\n")):
                return 409, {"error":"resident_command_unavailable"}
        elif self.report.get("workspace")!=1:
            return 409, {"error":"workspace_unavailable"}
        if not 1 <= len(body) <= 263168:
            return 400, {"error":"invalid_work"}
        self.kind, self.params = "work", body
        self.pending = secrets.token_hex(8)
        self.deadline = time.monotonic() + LIFETIME
        try:
            code, result = self._wait_step(self.session, True)
            if code != 200:
                return code, result
            if self.receipt is None:
                return 502, {"error":"no_receipt"}
            return 200, self.receipt
        finally:
            self.params = ""
            self.receipt = None

    def _queue_upgrade(self, body):
        try:
            params = body.decode("ascii")
        except UnicodeDecodeError:
            return 400, {"error": "invalid_upgrade"}
        if not re.fullmatch(rf"{VERSION} [0-9a-f]{{64}}", params):
            return 400, {"error": "invalid_upgrade"}
        version, sha = params.split()
        current = self.report.get("version")
        if not can_upgrade(self.report, self.protocol) or not isinstance(current, str) or not re.fullmatch(VERSION, current):
            return 409, {"error": "signed_update_unavailable"}
        if tuple(map(int, version.split("."))) <= tuple(map(int, current.split("."))):
            return 409, {"error": "not_newer"}
        if not release_matches(self.releases, version, sha):
            return 409, {"error": "release_mismatch"}
        self.kind, self.params = "upgrade", params
        self.pending = secrets.token_hex(8)
        self.deadline = time.monotonic() + LIFETIME
        self.upgrade = dict(request=self.pending, version=version, sha256=sha, state="queued")
        self.lock.notify_all()
        return 202, self.upgrade.copy()

    def _end_upgrade(self, state, error=None):
        self.upgrade["state"] = state
        if error:
            self.upgrade["error"] = error
        self.pending = None
        self.lock.notify_all()

    def _upgrade_poll(self, session, report, ack, result, protocol):
        job = self.upgrade
        delivered = job["state"] == "delivered"
        if session != self.session:
            if (delivered and protocol == 2 and report["scope"] == "foreground_nro"
                    and report.get("version") == job["version"] and report.get("resumed_update") == self.pending):
                self._end_upgrade("completed")
            else:
                self._end_upgrade("failed", "session_changed")
        elif delivered and ack == self.pending and result != "ok":
            self._end_upgrade("failed", result)
        elif (report["scope"] != "foreground_nro" or protocol != 2 or report.get("armed") != self.report.get("armed") or
              (not delivered and (not can_upgrade(report, protocol) or report.get("version") != self.report["version"]))):
            self._end_upgrade("failed", "signed_update_unavailable")

    def _wait_step(self, session, ack_only=False):
        """Reserve the slot until the operator has received this step's result."""
        self.step_id = self.pending
        self.ack_only = ack_only
        self.input_sent = False
        self.lock.notify_all()
        try:
            done = self.lock.wait_for(lambda: self.pending is None, timeout=LIFETIME)
            if self.session != session:
                return 409, {"error": "session_changed"}
            if not done or self.completed != self.step_id:
                return 504, {"error": "step_expired_or_cancelled"}
            if self.result != "ok":
                return 502, {"error": self.result}
            if ack_only:
                return 200, self._status(True)
            if not self.frame or self.frame[0] != self.step_id:
                return 409, {"error": "frame_unavailable"}
            return 200, self.frame[1]
        finally:
            self.pending = self.step_id = None
            self.ack_only = False
            self.settle = self.ready_at = 0
            self.lock.notify_all()

    def _next(self, session, wait):
        # Release the condition lock during both waits. A new session or a
        # stop cancels the old poll even if new work is already available.
        if wait and not self.pending:
            self.lock.wait_for(lambda: self.pending or self.session != session, timeout=POLL_WAIT)
        if self.pending and self.session == session and self.ready_at:
            job = self.pending
            self.lock.wait_for(lambda: self.pending != job or self.session != session,
                               timeout=max(0, self.ready_at - time.monotonic()))
        if self.session != session or not self.pending or time.monotonic() >= self.deadline:
            return 200, "waited" if wait else "idle"
        if self.kind == "upgrade":
            if self.upgrade["state"] != "queued":
                return 200, "idle"
            self.upgrade["state"] = "delivered"
            self.deadline = time.monotonic() + RELOAD_WAIT
        if self.step_id and self.kind in ("input", "step", "work"):
            # A lost response must never cause another button press.
            if self.input_sent:
                return 200, "idle"
            self.input_sent = True
        self.last = time.monotonic()
        if self.kind == "work":
            return 200, f"work {self.pending} ".encode() + self.params
        return 200, f"{self.kind} {self.pending} {self.params}".rstrip()

    def _status(self, online):
        features = ["step", "sync_ack"]
        if online and self.native:
            features.extend(("native_step", "batch", "preview"))
        if online and can_upgrade(self.report, self.protocol):
            features.append("signed_update")
        if online and self.report.get("workspace")==1 and self.report["scope"]=="foreground_nro":
            features.append("workspace")
        if online and self.protocol==2:
            if can_log(self.report):
                features.append("wolog")
            if self.report.get("extended_pad")==1:
                features.append("extended_pad")
            if self.report.get("handoff")==1 and self.report.get("remote_update") is True:
                features.append("handoff")
            if self.report.get("system_keys")==1 and self.report.get("armed"):
                features.append("system_keys")
        return {"online": online, "pending": self.pending, "ota": self.ota.copy(),
                "upgrade": self.upgrade.copy() if self.upgrade else None,
                "session": self.session, "features": features, "protocol": self.protocol,
                "result": self.result, "completed": self.completed, "report": self.report}

    def dispatch(self, path, method, headers, body):
        image = re.fullmatch("/v1/frame/([0-9a-f]{16})", path)
        roles = {"/v1/poll": ("POST", "device"), "/v1/status": ("GET", "operator"),
                 "/v1/work": ("POST", "operator"), "/v1/receipt": ("POST", "device"),
                 "/v1/probe": ("POST", "operator"), "/v1/input": ("POST", "operator"),
                 "/v1/screenshot": ("POST", "operator"), "/v1/frame": ("POST", "device"),
                 "/v1/step": ("POST", "operator"), "/v1/upgrade": ("POST", "operator"),
                 "/v1/update": ("GET", "device"), "/v1/update/nro": ("GET", "device")}
        if image:
            roles[path] = ("GET", "operator")
        if path not in roles or roles[path][0] != method:
            return 404, {"error": "unknown_route"}
        expected = "Bearer " + self.tokens[roles[path][1]]
        received = headers.get("Authorization", "")
        if not received.isascii() or not secrets.compare_digest(expected, received):
            return 401, {"error": "unauthorized"}
        if path in ("/v1/update", "/v1/update/nro"):
            if self.releases:
                artifact = self.releases / ("NXBridge.nro" if path.endswith("/nro") else "manifest.txt")
                try:
                    if artifact.stat().st_size <= (16 << 20):
                        content = artifact.read_bytes()
                        with self.lock:
                            self.ota[artifact.name] = int(time.time())
                        return 200, content
                except OSError:
                    pass
            return 404, {"error": "no_release"}
        with self.lock:
            now = time.monotonic()
            online = self.last is not None and now - self.last < LIVE
            if self.frame and now >= self.frame_expiry:
                self.frame = None
            if self.pending and self.kind == "upgrade":
                # A delivered update is expected to lose the heartbeat while the NRO reloads.
                if now >= self.deadline or (not online and self.upgrade["state"] == "queued"):
                    self._end_upgrade("expired")
            elif self.pending and (not online or now >= self.deadline):
                self.pending = None
                self.lock.notify_all()
            if image:
                if self.frame and self.frame[0] == image[1]:
                    return 200, self.frame[1]
                return 404, {"error": "no_frame"}
            if path == "/v1/status":
                return 200, self._status(online)
            if path == "/v1/work":
                if not online or self.pending or self.step_id:
                    return 409, {"error":"busy" if online else "offline"}
                if headers.get("X-NXB-Session") != self.session:
                    return 409, {"error":"session_changed"}
                return self._work(body)
            if path in ("/v1/probe", "/v1/input", "/v1/screenshot", "/v1/step", "/v1/upgrade"):
                kind = path.split("/")[-1]
                if kind == "upgrade":
                    if not online or self.pending or self.step_id:
                        return 409, {"error": "offline" if not online else "busy"}
                    if headers.get("X-NXB-Session") != self.session:
                        return 409, {"error": "session_changed"}
                    return self._queue_upgrade(body)
                step = kind == "step"
                sync = kind in ("input", "screenshot") and headers.get("X-NXB-Sync") == "1"
                if kind not in ("step", "input") and body:
                    return 400, {"error": "no_parameters_allowed"}
                extended=bool(self.report and self.report.get("extended_pad")==1)
                try:
                    if step and self.native:
                        params, settle = native_step_args(body,extended), 0
                    elif step:
                        if body.startswith(b"v2 "):
                            return 409, {"error": "native_step_required"}
                        kind, params, settle = step_args(body,extended)
                    else:
                        params = input_args(body,extended) if kind == "input" else ""
                except ValueError:
                    return 400, {"error": "invalid_input"}
                if not online or self.pending or self.step_id:
                    return 409, {"error": "offline" if not online else "busy"}
                if (step or sync) and headers.get("X-NXB-Session") != self.session:
                    return 409, {"error": "session_changed"}
                if self.report["scope"] == "sysmodule":
                    if kind == "probe":
                        return 409, {"error": "foreground_only"}
                    if not self.report["armed"] or self.report["remaining"] == 0:
                        return 409, {"error": "local_unlock_required"}
                if kind != "probe" and self.protocol != 2:
                    return 409, {"error": "upgrade_required"}
                self.kind, self.params = kind, params
                self.pending = secrets.token_hex(8)
                self.deadline = now + LIFETIME
                if step:
                    self.settle = settle
                    return self._wait_step(self.session)
                if sync:
                    return self._wait_step(self.session, ack_only=True)
                self.lock.notify_all()
                return 202, {"request": self.pending, "expires_in": LIFETIME}
            session = headers.get("X-NXB-Session", "")
            ack = headers.get("X-NXB-Ack", "")
            if not HEX.fullmatch(session) or (ack != "-" and not HEX.fullmatch(ack)):
                return 400, {"error": "invalid_session"}
            if path == "/v1/receipt":
                if (self.session != session or self.kind != "work" or self.pending != ack or
                        self.step_id != ack or not self.input_sent or not 1 <= len(body) <= 263168):
                    return 409, {"error":"stale_receipt"}
                self.receipt = body
                self.completed, self.pending, self.result, self.last = ack, None, "ok", now
                self.lock.notify_all()
                return 200, "idle"
            if path == "/v1/frame":
                if (session != self.session or self.kind not in ("screenshot", "step") or
                        self.pending != ack or (self.kind == "step" and not self.input_sent)):
                    return 409, {"error": "stale_frame"}
                if not 4 < len(body) <= MAX_JPEG or body[:2] != b"\xff\xd8" or body[-2:] != b"\xff\xd9":
                    return 400, {"error": "invalid_jpeg"}
                if self.kind == "step" and not (self.report.get("target") and not headers.get("X-NXB-Observed")):
                    try:
                        self.report = observed_report(self.report, headers.get("X-NXB-Observed", ""))
                    except (ValueError, RecursionError):
                        return 400, {"error": "invalid_observation"}
                self.frame = (ack, body)
                self.frame_expiry = now + 45
                self.last = now
                self.completed, self.pending, self.result = ack, None, "ok"
                self.lock.notify_all()
                return 200, "idle"
            result = headers.get("X-NXB-Result", "ok")
            if not re.fullmatch("[a-z0-9_]{1,40}", result):
                return 400, {"error": "invalid_result"}
            try:
                report = json.loads(body.decode("utf-8"))
                if (not isinstance(report, dict) or report.get("schema") != 1
                        or report.get("scope") not in ("foreground_nro", "sysmodule") or report.get("complete") is not True
                        or not isinstance(report.get("run"), str) or not report["run"]
                        or not isinstance(report.get("checks"), list)):
                    raise ValueError()
                if report["scope"] == "sysmodule":
                    # 0.0.9+ explicitly sends null. Older modules use a 0..600 countdown.
                    remaining = report.get("remaining", -1)
                    if (headers.get("X-NXB-Protocol") != "2" or report["run"] != session
                            or type(report.get("armed")) is not bool
                            or (remaining is not None and
                                (type(remaining) is not int or not 0 <= remaining <= 600))):
                        raise ValueError()
                    if "authorization" in report:
                        phase = report.get("phase")
                        if (report["authorization"] != "local_session"
                                or phase not in ("handoff", "no_application", "armed", "stopped")
                                or report["armed"] != (phase == "armed") or remaining is not None):
                            raise ValueError()
                        if phase == "stopped":
                            # A late close from an old process must not stop a newer session.
                            if session == self.session and self.report["scope"] == "sysmodule":
                                self.last = self.frame = self.pending = self.completed = None
                                self.result, self.report = "stopped", report
                                self.lock.notify_all()
                            return 200, "idle"
                        if session == self.session and self.report.get("phase") == "stopped":
                            return 409, {"error": "closed_session"}
            except (ValueError, RecursionError):
                return 400, {"error": "invalid_report"}
            protocol = 2 if headers.get("X-NXB-Protocol") == "2" else 1
            if self.pending and self.kind == "upgrade":
                self._upgrade_poll(session, report, ack, result, protocol)
            if (session != self.session or self.report["scope"] != report["scope"]
                    or self.report.get("armed") != report.get("armed")):
                self.pending = self.completed = None
                self.frame, self.result = None, ""
            if report["scope"] == "sysmodule" and report["remaining"] == 0:
                self.pending = None
            self.protocol = protocol
            self.native = self.protocol == 2 and headers.get("X-NXB-Step") == "1"
            if (self.step_id and not self.ack_only and self.pending == ack and
                    self.kind == "input" and result == "ok"):
                # Answer the HID acknowledgement with a screenshot command.
                # A second id keeps late acknowledgements and frames isolated.
                self.step_id = self.pending = secrets.token_hex(8)
                self.kind, self.params = "screenshot", ""
                self.ready_at = now + self.settle
            elif self.kind != "upgrade" and self.pending == ack and (result != "ok" or self.kind == "input" or
                    (self.kind == "probe" and self.report and self.report["run"] != report["run"])):
                self.completed, self.pending, self.result = ack, None, result
            self.session, self.last, self.report = session, now, report
            self.lock.notify_all()
            return self._next(session, headers.get("X-NXB-Wait") == "1" and self.protocol == 2 and
                              (report["scope"] == "foreground_nro" or report["armed"]))


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def handle(self):
        try:
            super().handle()
        except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
            # A client may disconnect before sending a request or reading its reply.
            self.close_connection = True

    def setup(self):
        self.request.settimeout(5)
        super().setup()

    def handle_request(self):
        length = self.headers.get("Content-Length", "0")
        limit = MAX_JPEG if self.path in ("/v1/frame","/v1/work","/v1/receipt") else MAX_BODY
        if (not re.fullmatch(r"[0-9]{1,6}", length) or int(length) > limit
                or "Transfer-Encoding" in self.headers or len(self.headers.get_all("Content-Length", [])) > 1):
            self.send_error(413)
            return
        data = self.rfile.read(int(length))
        status, response = self.server.relay.dispatch(self.path, self.command, self.headers, data)
        if isinstance(response, bytes):
            payload = response
            mime = "image/jpeg" if self.path == "/v1/step" or self.path.startswith("/v1/frame/") else "application/octet-stream"
        elif isinstance(response, str):
            payload, mime = response.encode(), "text/plain"
        else:
            payload, mime = json.dumps(response, ensure_ascii=False).encode(), "application/json"
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    do_GET = do_POST = handle_request

    def log_message(self, *args):
        pass  # Do not log device payloads, headers or request targets.


class Server(ThreadingHTTPServer):
    def service_actions(self):
        with self.relay.lock:
            if self.relay.frame and time.monotonic() >= self.relay.frame_expiry:
                self.relay.frame = None


def make_server(credentials, port, releases=None):
    server = Server(("127.0.0.1", port), Handler)
    server.relay = Relay(credentials, releases)
    return server


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def call(config, action, directory=Path("private"), data=None, *, sync_session=None):
    image = action.startswith("frame/")
    req = Request(origin(config["origin"]) + "/v1/" + action,
                  headers={"Authorization": "Bearer " + config["operator"]},
                  data=data, method="GET" if action == "status" or image else "POST")
    if sync_session is not None:
        if not HEX.fullmatch(sync_session):
            raise ValueError("Invalid session")
        if action != "upgrade":
            req.add_header("X-NXB-Sync","1")
        req.add_header("X-NXB-Session",sync_session)
    ca = directory / "bridge-ca.pem" if config.get("custom_ca") else None
    tls = HTTPSHandler(context=ssl.create_default_context(cafile=ca))
    handlers = [NoRedirect, tls]
    if urlsplit(req.full_url).hostname == "127.0.0.1":
        handlers.append(ProxyHandler({}))
    with build_opener(*handlers).open(req, timeout=20 if sync_session else 6) as response:
        return response.read() if image or action=="work" else json.load(response)


def upgrade(config, args):
    version, _, sha = read_manifest(args.manifest)
    directory = args.config.parent
    status = call(config, "status", directory)
    if not status.get("online") or "signed_update" not in status.get("features", ()):
        raise RuntimeError("An online NXBridge foreground session with signed_update is required")
    job = call(config, "upgrade", directory, f"{version} {sha}".encode("ascii"),
               sync_session=status["session"])
    request = job["request"]
    deadline = time.monotonic() + LIFETIME + RELOAD_WAIT + 2
    while args.wait and job["state"] in ("queued", "delivered"):
        if time.monotonic() >= deadline:
            raise TimeoutError(f"Upgrade {request} outcome unknown. Check status before retrying.")
        time.sleep(1)
        job = call(config, "status", directory).get("upgrade")
        if not job or job.get("request") != request:
            raise RuntimeError(f"Upgrade {request} no longer tracked. Check status before retrying.")
    print(json.dumps(job))
    if job["state"] in ("failed", "expired"):
        raise SystemExit(1)


def main():
    parser = argparse.ArgumentParser(prog="nx")
    sub = parser.add_subparsers(dest="action", required=True)
    new = sub.add_parser("init")
    new.add_argument("origin", help=f"IPv4[:port] (default HTTPS port {HTTPS_PORT}) or full HTTPS origin")
    new.add_argument("--directory", type=Path, default=Path("private"))
    new.add_argument("--ca", type=Path, help="Trust a dedicated PEM certificate for this pairing")
    serve = sub.add_parser("serve")
    serve.add_argument("--config", type=Path, default=Path("private/relay.json"))
    serve.add_argument("--port", type=int, default=18731, help="Internal HTTP port on 127.0.0.1")
    serve.add_argument("--releases", type=Path, default=Path("/opt/nxbridge/releases"))
    for name in ("probe", "status", "screenshot", "input", "upgrade"):
        cmd = sub.add_parser(name)
        cmd.add_argument("--config", type=Path, default=Path("private/operator.json"))
        if name in ("probe", "upgrade"):
            cmd.add_argument("--wait", action="store_true")
        if name == "upgrade":
            cmd.add_argument("--manifest", type=Path, required=True)
        if name == "screenshot":
            cmd.add_argument("-o", "--output", type=Path, required=True)
        if name == "input":
            cmd.add_argument("buttons", nargs="*", type=str.upper)
            cmd.add_argument("--left", type=int, nargs=2, default=[0,0])
            cmd.add_argument("--right", type=int, nargs=2, default=[0,0])
            cmd.add_argument("--ms", type=int, default=120)
    # The standalone relay deployed with python -I does not need CLI modules.
    if sys.argv[1:2] not in (["serve"], ["upgrade"]):
        if __package__:
            from .operator_client import add_commands, run
        else:
            from operator_client import add_commands, run
        add_commands(sub)
    args = parser.parse_args()
    if args.action in ("step", "flow", "watch"):
        return run(args)
    if args.action == "init":
        init(args.directory, args.origin, args.ca)
        print("Pairing files created in", args.directory)
        return
    config = json.loads(args.config.read_text(encoding="ascii"))
    if args.action == "upgrade":
        return upgrade(config, args)
    if args.action == "serve":
        with make_server(config, args.port, args.releases) as server:
            print("NXBridge listening on 127.0.0.1", server.server_port, flush=True)
            server.serve_forever()
        return
    data = None
    if args.action == "input":
        mask = sum(BUTTONS[b] for b in set(args.buttons))
        data = " ".join(map(str, [mask, *args.left, *args.right, args.ms])).encode()
        input_args(data)
    if args.action == "screenshot" and args.output.exists():
        raise FileExistsError(args.output)
    if args.action in ("input", "screenshot"):
        status = call(config, "status", args.config.parent)
        if not status.get("online"):
            raise RuntimeError("No online NXBridge device")
        if "sync_ack" in status.get("features", ()):
            result = call(config, args.action, args.config.parent, data, sync_session=status["session"])
            if args.action == "screenshot":
                request_id = result["completed"]
                jpeg = call(config, "frame/" + request_id, args.config.parent)
                with args.output.open("xb") as f:
                    f.write(jpeg)
                result = {"request": request_id, "image": str(args.output), "bytes": len(jpeg)}
            print(json.dumps(result, ensure_ascii=False, indent=2))
            return
    result = call(config, args.action, args.config.parent, data)
    if args.action in ("input", "screenshot") or (args.action == "probe" and args.wait):
        request_id = result["request"]
        deadline = time.monotonic() + result["expires_in"] + 1
        while time.monotonic() < deadline:
            time.sleep(0.5)
            result = call(config, "status", args.config.parent)
            if result["completed"] == request_id:
                if result["result"] != "ok":
                    raise RuntimeError("Device: " + result["result"])
                if args.action == "screenshot":
                    jpeg = call(config, "frame/" + request_id, args.config.parent)
                    with args.output.open("xb") as f:
                        f.write(jpeg)
                    result = {"request": request_id, "image": str(args.output), "bytes": len(jpeg)}
                break
            if result["pending"] != request_id:
                raise RuntimeError("Job expired or device session changed")
        else:
            raise TimeoutError("No fresh report received")
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    try:
        main()
    except HTTPError as exc:
        sys.exit(f"HTTP {exc.code}: {exc.reason} {exc.read(128)!r}")
    except (ValueError, KeyError, OSError, RuntimeError, URLError) as exc:
        sys.exit(str(exc))
