# NXBridge

NXBridge connects a paired Nintendo Switch to a command-line client over a LAN or a self-hosted HTTPS relay. Capture frames, send controller input, inspect WoPlay logs and test signed homebrew applications. A Codex skill is bundled with the portable kit.

## Quick start

1. Download the portable ZIP from [Releases](https://github.com/beiklive/NXBridge/releases/latest). Extract it and open a terminal inside `nxbridge-debug`. Use Python 3.10+ and a Switch already set up for Atmosphère and hbmenu.
2. Run `python -m pip install -r requirements.txt` and then `python -B -m host.pair` once. This generates a unique local pairing. Do not share the private directory.
3. Merge the packaged `switch/` directory and the generated `private/sdcard/switch/` directory into the SD card root. Run NXBridge in full application mode.
4. Start `python -B -m host.lan serve`. In another terminal in the same directory run `python -B -m host.lan doctor --wait 10` followed by `python -B -m host.lan app -o first.jpg`. Use a new output name each time.

The resident module can see other apps and send input. Hold the physical + and − buttons together in handheld mode to stop the session. Disable auto-start separately in the background management screen if previously enabled. Do not share credentials or logs.

To sign your own test NROs, build from source with devkitPro. After pairing, run `python tools/developer_key.py` and `make -B all`. Install your custom build manually. Official prebuilt binaries trust the project's public release key and do not include a private signing key.

[Chinese documentation](../README.md) · [Build](build.md) · [Skill](../skills/nxbridge-debug/SKILL.md) · [MIT License](../LICENSE)
