"""Foreground NXBridge development workspace, over the existing paired relay."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
import secrets
import re
import struct
import time
from urllib.error import HTTPError, URLError
from . import nx

BLOCK = 262144
LIMIT = 256 << 20
COMMANDS = ("probe","status","screenshot","input","upgrade","step","flow","watch")


def read_status(config, directory):
    for attempt in range(3):
        try:
            return nx.call(config,"status",directory)
        except HTTPError as exc:
            if exc.code not in (502,503,504) or attempt==2:
                raise
            exc.close()
        except (TimeoutError,ConnectionError,URLError):
            if attempt==2:
                raise
        time.sleep(.2*(attempt+1))


def doctor(path, wait=0):
    config=json.loads(path.read_text(encoding="ascii"))
    deadline=time.monotonic()+wait
    while True:
        state=read_status(config,path.parent)
        if state["online"] or time.monotonic()>=deadline:
            break
        time.sleep(.5)
    report=state.get("report") or {}
    mode="offline"
    if state["online"]:
        mode="target" if report.get("target") else report.get("scope","unknown")
    fields=("version","hos","battery","keep_awake","module_refresh","last_target","target",
            "run","responsive","elapsed_ms","frames","metrics","resume","target_sdk",
            "phase","armed","startup","pid","program_id","bridge_suspended","transport")
    return dict(online=state["online"],mode=mode,busy=bool(state.get("pending")),
                features=state["features"],report={k:report[k] for k in fields if k in report})


def decode_crash(data):
    if len(data)!=48 or data[:8]!=b"NXB-EX1\0":
        raise ValueError("Missing or incomplete exception record")
    reason,esr,pc,lr,sp,far=struct.unpack("<8xIIQQQQ",data)
    return dict(reason=reason,esr=hex(esr),pc=hex(pc),lr=hex(lr),sp=hex(sp),far=hex(far))


def screen_hint(report,frame):
    """Advisory only. Never use PID or a visual heuristic to authorize an input."""
    if report["scope"]=="foreground_nro":
        return "sdk_target" if report.get("target") else "nxbridge"
    try:
        from io import BytesIO
        from PIL import Image
        with Image.open(BytesIO(frame),formats=("JPEG",)) as img:
            if img.size not in ((320,180),(1280,720)):
                return "unknown"
            pixels=img.convert("L").resize((320,180)).load()
        # HOME has an icon strip with flat gutters and a row of large tiles.
        def edges(y):
            return sum(abs(pixels[x,y]-pixels[x-1,y]) for x in range(54,266))
        if (max(edges(y) for y in (119,122,150,152))<420 and
                edges(135)>1750 and max(edges(y) for y in (70,80,90))>700):
            return "home_likely"
    except (ImportError,OSError):
        pass
    return "unknown"


def navigate(path, action, output=None, preview=False):
    """Do not replay a system button, even if the associated screenshot fails."""
    from .operator_client import Client, SCREENSHOT, PREVIEW
    config=json.loads(path.read_text(encoding="ascii"))
    directory=path.parent
    if output:
        if output.exists() or output.is_symlink():
            raise FileExistsError(output)
        output.parent.mkdir(parents=True,exist_ok=True)

    def status():
        return read_status(config,directory)

    def submit(state,command,expected):
        data=nx.call(config,"work",directory,(command+"\n").encode(),sync_session=state["session"])
        if data!=expected:
            raise RuntimeError(data[:128].decode("utf8","replace"))

    def wait_change(old,feature):
        deadline=time.monotonic()+18
        while time.monotonic()<deadline:
            time.sleep(.25)
            state=status()
            if (state["online"] and state["session"]!=old["session"] and
                    feature in state["features"] and not state["pending"]):
                return state
        raise TimeoutError("Handoff not confirmed. Check app and screen before any further input.")

    state=status()
    if not state["online"] or state["pending"]:
        raise RuntimeError("Device offline or busy")
    result="observed"
    if action in ("home","background") and "handoff" in state["features"]:
        submit(state,"takeover" if action=="home" else "background",b"+ready")
        state=wait_change(state,"system_keys")
        if action=="home" and not state["report"].get("bridge_suspended"):
            raise RuntimeError("Resident did not confirm NXBridge PID")
        result="handed_off"
        if action=="background":
            # Exiting a forwarder may retire the app PID just after the first
            # resident poll. Let that transition finish before binding a frame.
            time.sleep(1.8)
            state=status()
    if action=="background":
        if not state["online"] or "system_keys" not in state["features"]:
            raise RuntimeError("Requires NXBridge foreground or active resident 0.0.23+")
    elif action=="foreground":
        if "handoff" not in state["features"]:
            if "system_keys" not in state["features"] or not state["report"].get("bridge_suspended"):
                raise RuntimeError("NXBridge is not suspended. Reopen it from hbmenu using the resident controls.")
            submit(state,"home",b"+sent")
            state=wait_change(state,"handoff")
            result="foreground_connected"
    elif action in ("home","capture"):
        if "system_keys" not in state["features"]:
            raise RuntimeError("Requires an active resident. For HOME, start from NXBridge or the resident.")
        submit(state,action,b"+sent")
        result="button_sent"
        time.sleep(.85 if action=="home" else .25)
        after=status()
        if after["session"]!=state["session"] and "handoff" not in after["features"]:
            raise RuntimeError("Session changed after key dispatch. Check app before proceeding.")
        state=after
    if not state["online"]:
        raise RuntimeError("Connection lost. Do not replay navigation keys.")
    frame=None
    if output or preview:
        from .operator_client import RelayError
        body=PREVIEW if preview else SCREENSHOT
        for attempt in range(4):
            try:
                with Client(config,directory) as client:
                    if client.session!=state["session"]:
                        raise RelayError(409,"session_changed")
                    client.check_support(body)
                    frame=client.step(body)
                break
            except RelayError as exc:
                if (action!="background" or result!="handed_off" or attempt==3 or
                        exc.detail not in ("session_changed","capture_failed","locked")):
                    raise
                time.sleep(.4)
                state=status()
                if not state["online"] or "system_keys" not in state["features"] or state["pending"]:
                    raise RuntimeError("Resident changed during handoff") from exc
    report=state.get("report") or {}
    info={k:report[k] for k in ("scope","phase","armed","pid","program_id","bridge_suspended",
                                "run","target","version","responsive","transport") if k in report}
    info.update(action=action,result=result,features=state["features"])
    if frame is not None:
        info["screen_hint"]=screen_hint(report,frame)
    if output:
        with output.open("xb") as f:
            f.write(frame)
        info.update(image=str(output),bytes=len(frame))
    return info


class Workspace:
    def __init__(self, config=Path("private/operator.json")):
        self.config = json.loads(config.read_text(encoding="ascii"))
        self.directory = config.parent
        status = self.status()
        if "workspace" not in status["features"]:
            raise RuntimeError("Requires a connected NXBridge 0.0.16+ foreground session")
        self.session = status["session"]
        self.resume = (status.get("report") or {}).get("resume")==1

    def status(self):
        return read_status(self.config,self.directory)

    def crash(self, job):
        if not re.fullmatch("[0-9a-f]{16}",job):
            raise ValueError("Expected a 16-digit hex run ID")
        name=f"results/{job}.crash"
        size,digest=self.info(name)
        if size!=48:
            raise ValueError("Unexpected exception record length")
        data=self.request(f"read {name} 0")
        if sha256(data).hexdigest()!=digest:
            raise RuntimeError("Exception record changed")
        return dict(id=job,**decode_crash(data))

    def metrics(self, seconds):
        end=time.monotonic()+seconds
        sample=None
        while True:
            status=self.status()
            if not status["online"] or status["session"]!=self.session:
                raise RuntimeError("Metrics session ended")
            report=status.get("report") or {}
            m=report.get("metrics") or {}
            if not m.get("sample_ms"):
                raise RuntimeError("Requires NXBridge or SDK 0.0.20+")
            if sample!=m["sample_ms"]:
                sample=m["sample_ms"]
                yield dict(run=report["run"],version=report["version"],**m)
            if time.monotonic()>=end:
                return
            time.sleep(.6)

    def request(self, command, payload=b""):
        if any(c in command for c in "\n\r\0"):
            raise ValueError("Invalid command")
        data = command.encode("ascii")+b"\n"+payload
        reply = nx.call(self.config, "work", self.directory, data, sync_session=self.session)
        if not reply.startswith(b"+"):
            raise RuntimeError(reply[:128].decode("ascii", "replace"))
        return reply[1:]

    def info(self, name):
        size, digest = self.request(f"info {name}").decode().split()
        if not 0 <= int(size) <= LIMIT or len(digest) != 64:
            raise ValueError("Invalid file metadata")
        return int(size), digest

    def upload(self, path, name):
        with path.open("rb") as f:
            total = path.stat().st_size
            if total > LIMIT:
                raise ValueError("File exceeds 256 MiB")
            h = sha256()
            while chunk := f.read(BLOCK):
                h.update(chunk)
            digest = h.hexdigest()
            f.seek(0)
            start=0
            if self.resume and total>BLOCK:
                count,prefix=self.request(f"partial {name} {digest}").decode().split()
                count=int(count)
                if 0<count<total and count%BLOCK==0:
                    check=sha256()
                    for _ in range(count//BLOCK):
                        check.update(f.read(BLOCK))
                    if check.hexdigest()==prefix:
                        start=count
                    f.seek(start)
            for offset in range(start, total or 1, BLOCK):
                chunk = f.read(BLOCK)
                if len(chunk) != min(BLOCK, total-offset):
                    raise ValueError("Source changed")
                receipt = self.request(f"put {name} {offset} {total} {digest}", chunk).decode()
                if receipt != (digest if offset+len(chunk)==total else str(offset+len(chunk))):
                    raise RuntimeError("Bad receipt")
        return digest

    def download(self, name, path):
        size, digest = self.info(name)
        h = sha256()
        with path.open("xb") as f:
            try:
                for offset in range(0, size, BLOCK):
                    chunk = self.request(f"read {name} {offset}")
                    if len(chunk) != min(BLOCK, size-offset):
                        raise RuntimeError("Short read")
                    f.write(chunk)
                    h.update(chunk)
                if h.hexdigest() != digest:
                    raise RuntimeError("SHA-256 mismatch")
            except BaseException:
                f.close()
                path.unlink()
                raise
        return digest

    def launch(self, path, key_path):
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        current = self.status()
        if (not current["online"] or current["session"] != self.session or
                (current.get("report") or {}).get("target_sdk") != 1):
            raise RuntimeError("Requires NXBridge 0.0.17+ with NextLoad support")
        if path.stat().st_size > 128 << 20:
            raise ValueError("Target exceeds 128 MiB")
        data = path.read_bytes()
        if current["report"].get("transport")=="lan" and b"NXBridge.LAN.v1 " not in data:
            raise ValueError("Rebuild this target with NXBridge SDK 0.0.24+ before launching on LAN")
        if (len(data)<128 or data[16:20]!=b"NRO0" or b"NXBridge.Target.v1\0" not in data or
                not 128 <= int.from_bytes(data[24:28],"little") <= len(data)):
            raise ValueError("Expected an NXBridge SDK test NRO")
        digest = sha256(data).hexdigest()
        name = f"builds/{digest}.nro"
        self.created = False
        key = Ed25519PrivateKey.from_private_bytes(key_path.read_bytes())
        try:
            if self.info(name) != (len(data),digest):
                raise RuntimeError("Existing target mismatch")
        except RuntimeError as exc:
            if str(exc) != "!missing":
                raise
            if self.upload(path, name)!=digest:
                raise RuntimeError("Target changed")
            self.created=True
        job = secrets.token_hex(8)
        signed = f"NXBridge.Dev.v1 {self.session} {job} {digest}".encode()
        signature = key.sign(signed).hex()
        if self.request(f"run {job} {digest} {signature}").decode()!=job:
            raise RuntimeError("Target was not accepted")
        return job, digest

    def wait_return(self, job, digest, seconds):
        end = time.monotonic()+seconds
        while time.monotonic()<end:
            time.sleep(.4)
            status = self.status()
            report = status.get("report") or {}
            target = report.get("last_target") or {}
            if (status.get("online") and status.get("session")!=self.session and
                    target.get("id")==job and target.get("sha256")==digest):
                if target.get("state")!="returned":
                    raise RuntimeError("Target interrupted")
                return target
        raise TimeoutError("No verified return. Check device status before retrying")

    def log_events(self, seconds):
        end = time.monotonic()+seconds
        seen = 0
        while True:
            status = self.status()
            r = status.get("report") or {}
            if not status["online"] or status["session"] != self.session:
                return
            if not r.get("target"):
                raise RuntimeError("No SDK target is running")
            lines = bytes.fromhex(r["log_hex"]).decode("utf-8","replace").splitlines()
            for line in lines:
                n, ms, message = line.split(" ",2)
                if int(n) > seen:
                    yield dict(run=r["run"],seq=int(n),ms=int(ms),message=message,missed=int(n)-seen-1)
                    seen = int(n)
            if time.monotonic()>=end:
                return
            time.sleep(.35)

    def control(self, operation, timeout=20):
        current = self.status()
        report = current.get("report") or {}
        job, digest = report.get("run"), report.get("target")
        if (operation not in ("finish","restart") or current["session"]!=self.session or
                not current["online"] or not digest or report.get("lifecycle")!=1 or
                not report.get("responsive",True)):
            raise RuntimeError("An active SDK target is required")
        if self.request(f"{operation} {job}") != b"accepted":
            raise RuntimeError("Target did not accept lifecycle request")
        if operation=="finish":
            return self.wait_return(job,digest,timeout)
        end=time.monotonic()+timeout
        while time.monotonic()<end:
            time.sleep(.35)
            state=self.status()
            r=state.get("report") or {}
            if (state.get("online") and state["session"]!=self.session and
                    r.get("target")==digest and r.get("run")==job):
                return dict(id=job,sha256=digest,state="restarted")
        raise TimeoutError("Target restart unconfirmed")


def main():
    if len(sys.argv)>2 and sys.argv[1]=="step" and sys.argv[2].upper() in ("HOME","CAPTURE"):
        sys.argv[1:3]=[sys.argv[2].lower()]
    if sys.argv[1:2] and sys.argv[1] in COMMANDS:
        return nx.main()
    p = argparse.ArgumentParser(epilog="Also available with --help after command: "+", ".join(COMMANDS))
    p.add_argument("--config", default=Path("private/operator.json"), type=Path)
    sub = p.add_subparsers(dest="action", required=True)
    navigation=("home","background","foreground","app","capture")
    for command in navigation:
        cmd=sub.add_parser(command)
        cmd.add_argument("-o","--output",type=Path)
        cmd.add_argument("--preview",action="store_true")
        cmd.add_argument("--config",type=Path,default=argparse.SUPPRESS)
    sub.add_parser("doctor").add_argument("--wait",type=int,default=0,metavar="SECONDS")
    sub.add_parser("crash").add_argument("run")
    sub.add_parser("ls").add_argument("name", nargs="?", default="-")
    launch = sub.add_parser("launch")
    launch.add_argument("path",type=Path)
    launch.add_argument("--wait",type=int,default=0,metavar="SECONDS")
    sub.add_parser("logs").add_argument("--seconds",type=int,default=10)
    from . import wolog
    wolog.add_commands(sub)
    sub.add_parser("metrics").add_argument("--seconds",type=int,default=0)
    sub.add_parser("finish")
    sub.add_parser("restart")
    sub.add_parser("reboot",help="Open the Switch restart prompt, requires handheld confirmation")
    test=sub.add_parser("test")
    test.add_argument("path",type=Path)
    test.add_argument("-o","--output",type=Path,required=True)
    test.add_argument("--plan",type=Path)
    test.add_argument("--restart",action="store_true")
    test.add_argument("--cleanup",action="store_true")
    for op in ("put", "get", "info", "remove"):
        q = sub.add_parser(op)
        q.add_argument("name")
        if op in ("put", "get"):
            q.add_argument("path", type=Path)
        if op == "remove":
            q.add_argument("--sha256", required=True)
    args = p.parse_args()
    if args.action in navigation:
        print(json.dumps(navigate(args.config,args.action,args.output,args.preview),ensure_ascii=False))
        return
    if args.action=="doctor":
        result=doctor(args.config,args.wait)
        print(json.dumps(result,ensure_ascii=False))
        if not result["online"]:
            raise SystemExit(2)
        return
    if args.action=="wolog":
        return wolog.run(args)
    w = Workspace(args.config)
    if args.action == "test":
        from .regression import run_test
        return run_test(args,w)
    if args.action=="crash":
        print(json.dumps(w.crash(args.run)))
    elif args.action == "metrics":
        for sample in w.metrics(args.seconds):
            print(json.dumps(sample),flush=True)
    elif args.action in ("finish","restart"):
        print(json.dumps(w.control(args.action)))
    elif args.action == "logs":
        for event in w.log_events(args.seconds):
            print(json.dumps(event,ensure_ascii=False),flush=True)
    elif args.action == "reboot":
        path=Path(__file__).resolve().parents[1]/"build/reboot.nro"
        job,digest=w.launch(path,args.config.parent/"update.key")
        print(json.dumps(dict(id=job,sha256=digest,state="prompt_requested",created=w.created)))
    elif args.action == "launch":
        job, digest = w.launch(args.path, args.config.parent/"update.key")
        print(json.dumps(dict(id=job,sha256=digest,state="accepted")),flush=True)
        if args.wait:
            print(json.dumps(w.wait_return(job,digest,args.wait)))
    elif args.action == "put":
        print(w.upload(args.path,args.name))
    elif args.action == "get":
        print(w.download(args.name,args.path))
    elif args.action == "remove":
        print(w.request(f"remove {args.name} {args.sha256}").decode())
    else:
        print(w.request(f"{args.action} {args.name}").decode())


if __name__ == "__main__":
    try:
        main()
    except HTTPError as exc:
        sys.exit(f"{exc.code} {exc.read(128)!r}")
    except (OSError, RuntimeError, ValueError, KeyError) as exc:
        sys.exit(str(exc))
