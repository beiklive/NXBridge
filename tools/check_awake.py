"""Measure successful idle notifications without touching the controller or screen."""
import argparse
import json
from pathlib import Path
import time
from urllib.error import HTTPError, URLError

from host import nx


def observe(status, seconds):
    if not 0 <= seconds <= 86400:
        raise ValueError("Expected a duration between 0 and 86400 seconds")
    start = time.monotonic()
    session = first = previous = None
    samples = 0
    changed = start
    while True:
        state = status()
        now = time.monotonic()
        if not state.get("online") or not state.get("session"):
            raise RuntimeError("Device offline")
        if session is None:
            session = state["session"]
        if session != state["session"]:
            raise RuntimeError("Device session changed")
        report = state.get("report") or {}
        awake = report.get("keep_awake")
        if not isinstance(awake, dict):
            raise RuntimeError("This device has no keep_awake report. Requires NXBridge 0.0.15+")
        count = awake.get("reports")
        if awake.get("active") is not True or awake.get("result") != 0:
            raise RuntimeError(f"Keep-awake inactive. Phase {report.get('phase', 'foreground')}, "
                               f"service result {awake.get('result')}")
        if type(count) is not int or count < 1 or (previous is not None and count < previous):
            raise RuntimeError("Invalid or reset keep-awake counter")
        if first is None:
            first = count
        if count != previous:
            changed = now
        # Allow for a long poll and a batch in progress around the 20 s tick.
        if now - changed > 35:
            raise RuntimeError("No new keep-awake notification for 35 seconds")
        previous = count
        samples += 1
        remaining = seconds - (now - start)
        if remaining <= 0:
            return dict(version=report.get("version"), scope=report.get("scope"),
                        elapsed_s=round(now-start, 2), samples=samples,
                        keep_awake=awake, new_reports=count-first,
                        battery=report.get("battery"), power_source=report.get("power_source"))
        time.sleep(min(5, remaining))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, default=0, help="0 for one read, 60+ for a sustained check")
    parser.add_argument("--config", type=Path, default=Path("private/operator.json"))
    args = parser.parse_args()
    try:
        config = json.loads(args.config.read_text(encoding="ascii"))
        result = observe(lambda: nx.call(config, "status", args.config.parent), args.seconds)
    except (HTTPError, URLError, OSError, RuntimeError, ValueError, KeyError) as exc:
        parser.exit(1, f"{exc}\n")
    print(json.dumps(result, ensure_ascii=False))


if __name__ == "__main__":
    main()
