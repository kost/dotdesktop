#!/usr/bin/python3
"""
Cycle external display layout on Sway: Right -> Left -> Mirror.
Dynamically detects internal panel (eDP-*) and any connected external outputs.
Usage: display_mode.py [cycle | right | left | mirror]
"""

import json
import os
import shutil
import subprocess
import sys

RUNTIME = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
STATE_FILE = os.path.join(RUNTIME, "sway-display-mode")
MODES = ("right", "left", "mirror")


def notify(title, body, urgency="normal", timeout=2500):
    subprocess.Popen(
        [
            "notify-send",
            "-u", urgency,
            "-h", "string:x-dunst-stack-tag:display-mode",
            "-t", str(timeout),
            title,
            body,
        ],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
    )


def swaymsg(*args):
    return subprocess.run(
        ["swaymsg", "-q", *args],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


def get_outputs():
    out = subprocess.check_output(["swaymsg", "-t", "get_outputs"], text=True)
    return json.loads(out)


def stop_mirror():
    subprocess.run(
        ["pkill", "-x", "wl-mirror"],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


def detect_current_mode(internal, externals):
    if subprocess.run(["pgrep", "-x", "wl-mirror"], stdout=subprocess.DEVNULL).returncode == 0:
        return "mirror"
    if os.path.exists(STATE_FILE):
        try:
            saved = open(STATE_FILE, encoding="utf-8").read().strip()
            if saved in MODES:
                return saved
        except OSError:
            pass
    if externals and internal:
        if externals[0]["rect"]["x"] < internal["rect"]["x"]:
            return "left"
    return "right"


def save_mode(mode):
    try:
        with open(STATE_FILE, "w", encoding="utf-8") as f:
            f.write(mode)
    except OSError:
        pass


def main():
    outputs = get_outputs()
    internal = next((o for o in outputs if o["name"].startswith("eDP")), None)
    externals = [o for o in outputs if o is not internal and o.get("active", True)]

    if not internal or not externals:
        notify("Display Mode", "No external display detected.")
        return

    action = sys.argv[1] if len(sys.argv) > 1 else "cycle"
    cur = detect_current_mode(internal, externals)
    if action == "cycle":
        target = MODES[(MODES.index(cur) + 1) % len(MODES)]
    elif action in MODES:
        target = action
    else:
        print(f"Usage: {sys.argv[0]} [cycle|right|left|mirror]", file=sys.stderr)
        sys.exit(1)

    in_name = internal["name"]
    in_w = internal["rect"]["width"]
    ext_names = [e["name"] for e in externals]

    if target == "right":
        stop_mirror()
        swaymsg("output", in_name, "enable", "pos", "0", "0")
        x = in_w
        for e in externals:
            swaymsg("output", e["name"], "enable", "pos", str(x), "0")
            x += e["rect"]["width"]
        save_mode("right")
        notify("Display Mode: Right", f"{in_name}  │  {' + '.join(ext_names)}")

    elif target == "left":
        stop_mirror()
        x = 0
        for e in externals:
            swaymsg("output", e["name"], "enable", "pos", str(x), "0")
            x += e["rect"]["width"]
        swaymsg("output", in_name, "enable", "pos", str(x), "0")
        save_mode("left")
        notify("Display Mode: Left", f"{' + '.join(ext_names)}  │  {in_name}")

    elif target == "mirror":
        if not shutil.which("wl-mirror"):
            notify(
                "Mirror Requires wl-mirror",
                "Install it once:\nsudo apt-get install -y wl-mirror",
                urgency="normal",
                timeout=5000,
            )
            save_mode("mirror")
            return
        stop_mirror()
        swaymsg("output", in_name, "enable", "pos", "0", "0")
        x = in_w
        for e in externals:
            swaymsg("output", e["name"], "enable", "pos", str(x), "0")
            x += e["rect"]["width"]
            swaymsg("exec", f"wl-mirror --fullscreen-output {e['name']} {in_name}")
        save_mode("mirror")
        notify("Display Mode: Mirror", f"{in_name}  ⇄  {' + '.join(ext_names)}")


if __name__ == "__main__":
    main()
