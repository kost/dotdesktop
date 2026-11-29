#!/usr/bin/python3
"""
Waybar custom/* JSON module runner reusing SystemMonitor from status_bar.py.
Keeps Waybar and swaybar 100% in sync (including all 5 verbosity modes,
zero-fork IPv4/Wi-Fi/VPN detection, and event-driven PipeWire audio).
"""

import json
import os
import signal
import subprocess
import sys
import threading

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import status_bar as sb

HUD_MODE_FILE = os.path.join(sb.RUNTIME_DIR, "sway-hud-mode")


def emit(text, css_class="", tooltip=""):
    payload = {"text": text}
    if css_class:
        payload["class"] = css_class
    if tooltip:
        payload["tooltip"] = tooltip
    sys.stdout.write(json.dumps(payload) + "\n")
    sys.stdout.flush()


def one_shot(action):
    mon = sb.SystemMonitor()
    if action == "battery-cycle":
        order = ["power-saver", "balanced", "performance"]
        cur = mon.get_power_profile(force=True)
        nxt = order[(order.index(cur) + 1) % len(order)] if cur in order else "balanced"
        subprocess.run(
            ["powerprofilesctl", "set", nxt],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        sb.spawn(["notify-send", "-t", "2500", "Power Profile", f"Switched to: {nxt}"])
        sb.spawn(["pkill", "-USR1", "-f", "waybar_module.py battery"])
    elif action == "battery-info":
        bat = mon.get_battery()
        if bat:
            msg = (
                f"Status: {bat['status']}\n"
                f"Charge: {bat['cap']}%\n"
                f"Power: {bat['watts']:.2f} W\n"
                f"ETA: {bat['eta'] or 'N/A'}\n"
                f"Profile: {mon.get_power_profile(force=True)}"
            )
            sb.spawn(["notify-send", "-t", "5000", "Battery Telemetry", msg])
    elif action == "hud-once":
        lbl = sb.read_text(HUD_MODE_FILE, "ALL")
        emit(
            f"<span foreground='{sb.C_CYAN}'>{sb.ICON_HUD}</span> <span foreground='{sb.C_DIM}'>HUD:{sb.h(lbl)}</span>",
            "ok",
            "Left-click: toggle HUD · Right-click: cycle log filter",
        )
    elif action == "hud-cycle":
        modes = ["ALL", "SEC", "ERR"]
        cur = sb.read_text(HUD_MODE_FILE, "ALL")
        nxt = modes[(modes.index(cur) + 1) % len(modes)] if cur in modes else "SEC"
        try:
            with open(HUD_MODE_FILE, "w", encoding="utf-8") as f:
                f.write(nxt)
        except OSError:
            pass
        sb.spawn(["pkill", "-USR2", "cyberpunk-hud"])
        sb.spawn(["pkill", "-RTMIN+9", "waybar"])


def render_module(mon, mod):
    mon.verbosity_idx = mon._load_verbosity()
    mode = mon.verbosity

    if mod == "net":
        if mode not in ("full", "normal", "brief"):
            return "", "hidden", ""
        ifaces = mon.get_active_interfaces()
        if not ifaces:
            return f"<span foreground='{sb.C_RED}'>{sb.ICON_OFFLINE} OFFLINE</span>", "offline", "No active interface"
        compact = (mode == "brief")
        parts = []
        tips = []
        has_vpn = False
        for info in ifaces:
            ip_part = "" if compact else f" <span foreground='{sb.C_DIM}'>{sb.h(info['ip'])}</span>"
            if info["is_vpn"]:
                has_vpn = True
                icon, ic = sb.ICON_VPN, sb.C_GREEN
                label = f"{sb.h(info['iface'])}" if compact else f"{sb.h(info['iface'])} {sb.h(info['ip'])}"
            elif info["is_wifi"]:
                icon, ic = sb.ICON_WIFI, sb.C_CYAN
                ssid_s = f" {sb.h(info['ssid'])}" if info["ssid"] else ""
                sig_s = f" {sb.h(info['signal'])}%" if info["signal"] else ""
                label = f"{sb.h(info['iface'])}{ssid_s}{sig_s}{ip_part}"
            else:
                icon, ic = sb.ICON_ETH, sb.C_BLUE
                label = f"{sb.h(info['iface'])}{ip_part}"

            if compact:
                parts.append(f"<span foreground='{ic}'>{icon}</span> <span foreground='{sb.C_TEXT}'>{label}</span>")
            else:
                rx_c = sb.C_GREEN if info["rx"] > 200_000 else sb.C_CYAN
                tx_c = sb.C_AMBER if info["tx"] > 100_000 else sb.C_BLUE
                rates = (
                    f"<span foreground='{rx_c}'>▼{sb.fmt_rate(info['rx'])}</span> "
                    f"<span foreground='{tx_c}'>▲{sb.fmt_rate(info['tx'])}</span>"
                )
                parts.append(f"<span foreground='{ic}'>{icon}</span> <span foreground='{sb.C_TEXT}'>{label}</span>  {rates}")
            tips.append(f"{info['iface']}: {info['ip']}  ▼{sb.fmt_rate(info['rx'])} ▲{sb.fmt_rate(info['tx'])}")
        sep = f" <span foreground='{sb.C_BORDER}'>│</span> "
        return sep.join(parts), ("vpn" if has_vpn else "ok"), "\n".join(tips)

    if mod == "sys":
        if mode == "minimal":
            return "", "hidden", ""
        cpu = mon.get_cpu_pct()
        temp = mon.get_cpu_temp()
        cpu_c = sb.C_RED if cpu >= 80 else (sb.C_AMBER if cpu >= 50 else sb.C_CYAN)
        temp_s = ""
        if temp is not None:
            tc = sb.C_RED if temp >= 80 else (sb.C_AMBER if temp >= 65 else sb.C_DIM)
            temp_s = f" <span foreground='{tc}'>{sb.ICON_TEMP}{int(round(temp))}°C</span>"
        used_g, total_g, mem_pct = mon.get_mem()
        mem_c = sb.C_RED if mem_pct >= 85 else (sb.C_AMBER if mem_pct >= 65 else sb.C_BLUE)
        txt = (
            f"<span foreground='{cpu_c}'>{sb.ICON_CPU} {cpu:4.1f}%</span>{temp_s}"
            f"  <span foreground='{sb.C_BORDER}'>│</span>  "
            f"<span foreground='{mem_c}'>{sb.ICON_RAM}</span> <span foreground='{sb.C_TEXT}'>{used_g:.1f}/{total_g:.0f}G</span>"
        )
        return txt, "ok", f"CPU: {cpu:.1f}%  RAM: {used_g:.1f}/{total_g:.0f} GiB ({mem_pct:.0f}%)"

    if mod == "audio":
        if mode == "minimal":
            return "", "hidden", ""
        vol, muted = mon.get_audio()
        if muted:
            return f"<span foreground='{sb.C_MUTED}'>{sb.ICON_VOL_MUTE} MUTE</span>", "muted", "Audio Muted (click to unmute)"
        icon = sb.ICON_VOL_HI if vol >= 50 else sb.ICON_VOL_LO
        return f"<span foreground='{sb.C_CYAN}'>{icon}</span> <span foreground='{sb.C_TEXT}'>{vol}%</span>", "ok", f"Volume: {vol}% (scroll ±5%, click mute)"

    if mod == "battery":
        bat = mon.get_battery()
        if not bat:
            return "", "hidden", ""
        cap, st = bat["cap"], bat["status"]
        if st == "Charging":
            icon, bc, cls = sb.ICON_BOLT, sb.C_GREEN, "charging"
        elif st in ("Full", "Not charging"):
            icon, bc, cls = sb.ICON_PLUG, sb.C_GREEN, "charging"
        else:
            cls = "critical" if cap <= 15 else "ok"
            if cap >= 85: icon, bc = sb.ICON_BAT_4, sb.C_GREEN
            elif cap >= 60: icon, bc = sb.ICON_BAT_3, sb.C_CYAN
            elif cap >= 35: icon, bc = sb.ICON_BAT_2, sb.C_BLUE
            elif cap >= 18: icon, bc = sb.ICON_BAT_1, sb.C_AMBER
            else: icon, bc = sb.ICON_BAT_0, sb.C_RED
        extra_s = ""
        prof = mon.get_power_profile()
        if mode == "full":
            extra = []
            if bat["watts"] > 0.1: extra.append(f"{bat['watts']:.1f}W")
            if bat["eta"]: extra.append(bat["eta"])
            p_tag = {"performance": "PRF", "balanced": "BAL", "power-saver": "SAV"}.get(prof, "")
            if p_tag: extra.append(p_tag)
            if extra:
                extra_s = f" <span foreground='{sb.C_DIM}'>({' '.join(extra)})</span>"
        tip = f"{st} · {cap}% · {bat['watts']:.1f}W · {bat['eta'] or 'N/A'} · Profile: {prof}"
        return f"<span foreground='{bc}'><b>{icon} {cap}%</b></span>{extra_s}", cls, tip

    if mod == "hud":
        if mode == "minimal":
            return "", "hidden", ""
        lbl = sb.read_text(HUD_MODE_FILE, "ALL")
        return f"<span foreground='{sb.C_CYAN}'>{sb.ICON_HUD}</span> <span foreground='{sb.C_DIM}'>HUD:{sb.h(lbl)}</span>", "ok", "Left-click: toggle HUD · Right-click: cycle log filter"

    return "", "hidden", ""


def main():
    if len(sys.argv) < 2:
        sys.exit(1)
    mod = sys.argv[1]
    if mod in ("battery-cycle", "battery-info", "hud-once", "hud-cycle"):
        one_shot(mod)
        return

    signal.signal(signal.SIGPIPE, signal.SIG_DFL)
    mon = sb.SystemMonitor()

    def on_usr1(_sig, _frame):
        if mod == "battery":
            mon.get_power_profile(force=True)
        mon.wakeup.set()

    signal.signal(signal.SIGUSR1, on_usr1)

    if mod == "audio":
        threading.Thread(target=sb.audio_listener, args=(mon,), daemon=True).start()

    interval = {"net": 2.0, "sys": 2.0, "battery": 5.0, "audio": 30.0, "hud": 30.0}.get(mod, 2.0)

    while True:
        with mon.lock:
            text, cls, tip = render_module(mon, mod)
        emit(text, cls, tip)
        mon.wakeup.wait(interval)
        mon.wakeup.clear()


if __name__ == "__main__":
    main()
