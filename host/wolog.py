"""Read only WoPlay's on-disk frontend and core logs, on one NXBridge session."""
from hashlib import sha256
import json
import time
from pathlib import Path
import re
from . import nx

BLOCK=65536
LIMIT=2*1024*1024


class Logs:
    def __init__(self,path,after_exit=None):
        self.config=json.loads(path.read_bytes())
        self.directory=path.parent
        self.state=nx.call(self.config,"status",self.directory)
        if not self.state.get("online") or "wolog" not in self.state["features"]:
            raise RuntimeError("Requires NXBridge 0.0.25+ foreground or armed resident and matching relay")
        if after_exit is not None:
            self.wait_for_exit(after_exit)
        self.session=self.state["session"]
        self.interval=.16 if self.state["report"].get("transport")=="cloud" else 0
        self.next_request=0.0

    def wait_for_exit(self,seconds):
        if not 1<=seconds<=3600:
            raise ValueError("Use --after-exit 1..3600 seconds")
        deadline=time.monotonic()+seconds
        report=self.state["report"]
        if report["scope"]!="sysmodule" or type(report.get("pid")) is not int:
            raise RuntimeError("Waiting for exit requires an armed resident")
        initial=report["pid"]
        # Closing the application creates a new session. Bind all reads to
        # the confirmed idle session, never replay a command across a change.
        idle=None
        while True:
            report=self.state.get("report") or {}
            if self.state["online"]:
                if report.get("scope")!="sysmodule" or "wolog" not in self.state["features"]:
                    raise RuntimeError("Resident no longer armed")
                if report.get("pid") not in (0,initial):
                    raise RuntimeError("Another application started. Check the session and log timestamps")
                if report.get("pid")==0:
                    if self.state["session"]==idle:
                        return
                    idle=self.state["session"]
                else:
                    idle=None
            else:
                idle=None
            if time.monotonic()>=deadline:
                raise TimeoutError("Application exit not confirmed. HOME alone only suspends the application")
            time.sleep(.5)
            self.state=nx.call(self.config,"status",self.directory)

    def request(self,command):
        body=(command+"\n").encode("ascii")
        if not nx.log_request(body):
            raise ValueError("Invalid WoPlay log request")
        # Operator, poll and receipt share the public IP's 24 requests/s quota.
        if self.interval:
            time.sleep(max(0,self.next_request-time.monotonic()))
            self.next_request=time.monotonic()+self.interval
        reply=nx.call(self.config,"work",self.directory,body,sync_session=self.session)
        if not reply.startswith(b"+"):
            raise RuntimeError(reply[:96].decode("ascii","replace"))
        return reply[1:]

    def listing(self):
        files={}
        for line in self.request("wolog list").decode("ascii").splitlines():
            name,size,mtime=line.split(" ")
            if (not nx.log_name(name) or name in files or not size.isdigit() or
                    any(re.fullmatch(r"(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])",part.split(".")[0],re.I)
                        for part in name.split("/"))):
                raise ValueError("Invalid log listing")
            files[name]=dict(size=int(size),mtime=int(mtime))
        return files

    def read(self,name,start,count):
        data=self.request(f"wolog read {name} {start} {count}")
        if len(data)!=count:
            raise RuntimeError("!log_changed")
        return data

    def snapshot(self,name,size):
        # Appends after the listing are fine. A rotation/truncation must not
        # silently combine two versions of a log into one local file.
        if not 0<=size<=LIMIT:
            raise ValueError(f"{name} exceeds 2 MiB")
        data=b"".join(self.read(name,i,min(BLOCK,size-i)) for i in range(0,size,BLOCK))
        if self.request(f"wolog hash {name} {size}")!=sha256(data).hexdigest().encode():
            raise RuntimeError("!log_changed")
        return data


def add_commands(sub):
    cmd=sub.add_parser("wolog",help="Read WoPlay logs without changing the active application")
    actions=cmd.add_subparsers(dest="operation",required=True)
    actions.add_parser("list")
    tail=actions.add_parser("tail")
    tail.add_argument("name",nargs="?",default="frontend.log")
    tail.add_argument("--lines",type=int,default=60)
    pull=actions.add_parser("pull")
    pull.add_argument("names",nargs="*",help="Exact names from list, defaults to frontend.log")
    pull.add_argument("--all",action="store_true",help="Include all current and previous log files")
    pull.add_argument("--previous",action="store_true",help="Also include previous versions if available")
    pull.add_argument("--platform",help="Include this system's cores and the frontend")
    pull.add_argument("--after-exit",type=int,metavar="SECONDS",
                      help="Wait for application exit on an armed resident. Does not close anything")
    pull.add_argument("-o","--output",required=True,type=Path)


def select(files,args):
    if args.all:
        if args.names or args.platform:
            raise ValueError("Use --all or a specific selection")
        return sorted(files)
    names=list(args.names)
    if args.platform:
        core=[n for n in files if (n.startswith(args.platform+"/") or n==args.platform+".log")
              and n.endswith(".log")]
        if not core:
            raise ValueError("No current logs for this platform. Check wolog list")
        names.extend(core)
        if "frontend.log" in files:
            names.append("frontend.log")
    if not names:
        names=["frontend.log"]
    for name in list(names):
        if name not in files:
            raise ValueError(f"Missing log {name}. Check wolog list")
        if args.previous and name+".previous" in files:
            names.append(name+".previous")
    return sorted(set(names))


def run(args):
    client=Logs(args.config,getattr(args,"after_exit",None))
    files=client.listing()
    state=client.state["report"]
    result={k:state[k] for k in ("transport","version","scope","pid","program_id","run") if k in state}
    if args.operation=="list":
        print(json.dumps(dict(result,files=files)))
        return
    if args.operation=="tail":
        if args.name not in files or args.lines<1:
            raise ValueError("Check --lines and wolog list. The writer may still hold this log")
        size=files[args.name]["size"]
        count=min(size,BLOCK)
        data=client.read(args.name,size-count,count)
        lines=data.decode("utf8","replace").splitlines()
        if size>count:
            lines=lines[1:]
        print("\n".join(lines[-args.lines:]))
        return
    names=select(files,args)
    if not names:
        raise RuntimeError("No WoPlay logs found")
    root=args.output
    root.mkdir(parents=True,exist_ok=False)
    result.update(files={},errors={})
    if args.platform and "frontend.log" not in names:
        result["errors"]["frontend.log"]="Missing or writer still active"
    for name in names:
        try:
            info=files[name]
            try:
                data=client.snapshot(name,info["size"])
            except RuntimeError as exc:
                if str(exc)!="!log_changed":
                    raise
                info=client.listing().get(name)
                if not info:
                    raise RuntimeError("!log_rotated") from exc
                data=client.snapshot(name,info["size"])
            dest=root/name
            dest.parent.mkdir(exist_ok=True)
            with dest.open("xb") as stream:
                stream.write(data)
            result["files"][name]=dict(info,sha256=sha256(data).hexdigest())
        except (RuntimeError,ValueError) as exc:
            result["errors"][name]=str(exc)
        except OSError as exc:
            result["errors"][name]=str(exc)
            result["incomplete"]=True
            break
    with (root/"snapshot.json").open("x",encoding="utf8") as manifest:
        json.dump(result,manifest,indent=2)
    print(json.dumps(dict(directory=str(root),saved=len(result["files"]),errors=result["errors"])))
    if result["errors"]:
        raise SystemExit(1)
