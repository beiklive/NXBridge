"""One foreground SDK regression. All controls are bound to this launch."""
from html import escape
from io import BytesIO
from pathlib import Path
import json
import time
from .operator_client import Client, SCREENSHOT, Step, _encode, _execute, _prepare


def smoke_selection(frame):
    from PIL import Image
    with Image.open(BytesIO(frame)) as picture:
        if picture.size!=(1280,720):
            raise ValueError("Expected a full smoke frame")
        found=[]
        for i in range(5):
            red,green,blue=picture.getpixel((90+224*i,215))
            if green>80 and green-red>55 and blue-red>55:
                found.append(i+1)
        return dict(label=str(found[0]) if len(found)==1 else None, candidates=found)


def smoke_steps(output):
    for i,key in enumerate((None,"RIGHT","LEFT"),1):
        body=_encode([key],ms=90,settle=90) if key else SCREENSHOT
        yield Step(body,output/f"{i:03d}.jpg","4" if i==2 else "3",smoke_selection,1200)


def save_report(output, report):
    data=json.dumps(report,indent=2,ensure_ascii=False)
    (output/"report.json").write_text(data,encoding="utf-8")
    ok=report["ok"]
    cards=[]
    for index,step in enumerate(report["steps"],1):
        if "image" not in step:
            continue
        image=escape(Path(step["image"]).name)
        verdict="通过" if step.get("passed") else "失败"
        label=escape(str(step.get("match",{}).get("label","—")))
        cards.append(f'<figure><a href="{image}"><img src="{image}"></a><figcaption>'
                     f'{index:02d}　{verdict}　·　选中 {label}　·　{step["step_ms"]:.0f} ms</figcaption></figure>')
    page=f"""<!doctype html><html lang="zh"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>NXBridge 实机回归</title>
<style>body{{background:#f2f5fa;color:#16283e;margin:5%;font:16px/1.6 system-ui}}
h1{{letter-spacing:-1px}}b{{color:{'#097766' if ok else '#b22832'}}}
section{{display:grid;gap:16px;grid-template-columns:repeat(auto-fit,minmax(min(325px,100%),1fr))}}
img{{width:100%}}figure,pre{{background:white;padding:14px;margin:0;border-radius:8px;overflow:auto}}
pre{{font-size:13px;margin-top:20px}}a{{color:#1556a2}}</style>
<h1>NXBridge　实机回归　<b>{'通过' if ok else '失败'}</b></h1>
<p>版本 {escape(report['version'])}　·　任务 {escape(report.get('id','—'))}　·　总耗时 {report['elapsed_s']} 秒</p>
<section>{''.join(cards)}</section><p><a href="report.json">完整记录</a>
{' · <a href="target.log">程序日志</a>' if (output/'target.log').exists() else ''}</p>
<details open><summary>运行数据</summary><pre>{escape(data)}</pre></details></html>"""
    (output/"report.html").write_text(page,encoding="utf-8")


def wait_target(config, bridge, job, digest):
    from .lab import Workspace
    end=time.monotonic()+20
    while time.monotonic()<end:
        state=bridge.status()
        r=state.get("report") or {}
        if (state["online"] and r.get("target")==digest and r.get("run")==job and
                r.get("lifecycle")==1 and r.get("frames",0)>0):
            w=Workspace(config)
            if w.session!=state["session"]:
                raise RuntimeError("Target changed during startup")
            return w,r
        if (r.get("last_target") or {}).get("id")==job:
            raise RuntimeError("Target exited before registration")
        time.sleep(.25)
    raise TimeoutError("Target did not register within 20 seconds")


def check_progress(state,session,job,digest,initial):
    r=state.get("report") or {}
    if (not state["online"] or state["session"]!=session or
            r.get("target")!=digest or r.get("run")!=job):
        raise RuntimeError("SDK session changed")
    if not r.get("responsive",True) or r.get("frames",0)<=initial:
        raise RuntimeError("No frame progress from target")
    return r


def run_test(args, bridge):
    from .lab import Workspace
    start=time.monotonic()
    output=args.output
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    if args.plan:
        args.action="flow"
        args.preview=False
        steps=_prepare(args)
    else:
        if args.path.name!="smoke.nro":
            raise ValueError("Provide --plan for a custom target")
        steps=list(smoke_steps(output))
        output.mkdir(parents=True)
    report=dict(ok=False,version=bridge.status()["report"]["version"],steps=[],samples=[])
    app=None
    try:
        job,digest=bridge.launch(args.path,args.config.parent/"update.key")
        report.update(id=job,sha256=digest)
        try:
            app,doc=wait_target(args.config,bridge,job,digest)
            report["samples"].append(doc.get("metrics"))
            with Client(app.config,app.directory) as client:
                if client.session!=app.session:
                    raise RuntimeError("Target session changed")
                for step in steps:
                    client.check_support(step.body)
                for step in steps:
                    record={}
                    report["steps"].append(record)
                    record["passed"]=_execute(client,step,record)
                    if not record["passed"]:
                        raise RuntimeError("Visual assertion failed")
            report["events"]=list(app.log_events(.6))
            current=check_progress(app.status(),app.session,job,digest,doc["frames"])
            report["samples"].append(current.get("metrics"))
            report["frames_advanced"]=current["frames"]-doc["frames"]
            report["keep_awake"]=current.get("keep_awake")
            report["missed_events"]=sum(e["missed"] for e in report["events"])
            if args.restart:
                report["restart"]=app.control("restart")
                app,doc=wait_target(args.config,bridge,job,digest)
                report["samples"].append(doc.get("metrics"))
        finally:
            if app is not None:
                state=app.status()
                r=state.get("report") or {}
                if (state.get("online") and state["session"]==app.session and
                        r.get("run")==job and r.get("target")==digest):
                    report["return"]=app.control("finish")
                else:
                    report["return"]=bridge.wait_return(job,digest,8)
                returned=Workspace(args.config)
                receipts={}
                for ext in (".json",".log"):
                    name="results/"+job+ext
                    receipts[name]=returned.download(name,output/("target"+ext))
                previous="results/"+job+".log.previous"
                try:
                    receipts[previous]=returned.download(previous,output/"target.log.previous")
                except RuntimeError as exc:
                    if str(exc)!="!missing":
                        raise
                result=json.loads((output/"target.json").read_text())
                if result!=report["return"] or result.get("failure"):
                    raise RuntimeError("Target reported failure or receipts differ")
                if args.cleanup:
                    if bridge.created:
                        receipts["builds/"+digest+".nro"]=digest
                    for name,h in receipts.items():
                        returned.request(f"remove {name} {h}")
                    report["cleaned"]=list(receipts)
        report["ok"]=True
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        report["elapsed_s"]=round(time.monotonic()-start,2)
        save_report(output,report)
        print(json.dumps(dict(ok=report["ok"],report=str(output/"report.html"),elapsed_s=report["elapsed_s"])))
