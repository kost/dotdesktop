#!/usr/bin/python3
"""
Cyberpunk Bottom Panel for swaybar (i3bar JSON v1 + Pango + Click Events).
Displays dynamic active network interface stats, CPU/temp, RAM, audio,
detailed battery status (%, W, ETA, power profile), HUD toggle, and clock.
"""

import ctypes
import fcntl
import json
import os
import re
import select
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
from html import escape as h

# FontAwesome 4.7 icons (installed via fonts-font-awesome)
ICON_WIFI     = "\uf1eb"
ICON_ETH      = "\uf0e8"
ICON_VPN      = "\uf132"
ICON_OFFLINE  = "\uf071"
ICON_CPU      = "\uf0e4"
ICON_TEMP     = "\uf2c9"
ICON_RAM      = "\uf2db"
ICON_VOL_HI   = "\uf028"
ICON_VOL_LO   = "\uf027"
ICON_VOL_MUTE = "\uf026"
ICON_BOLT     = "\uf0e7"
ICON_PLUG     = "\uf1e6"
ICON_BAT_4    = "\uf240"
ICON_BAT_3    = "\uf241"
ICON_BAT_2    = "\uf242"
ICON_BAT_1    = "\uf243"
ICON_BAT_0    = "\uf244"
ICON_CLOCK    = "\uf017"
ICON_CAL      = "\uf073"
ICON_HUD      = "\uf120"

# Cyberpunk palette
C_BG_CHIP   = "#111827"
C_BG_ACCENT = "#162235"
C_BORDER    = "#1e3a5f"
C_CYAN      = "#00e5ff"
C_BLUE      = "#38bdf8"
C_GREEN     = "#00ff9d"
C_AMBER     = "#ff9f1c"
C_RED       = "#ff2a55"
C_MUTED     = "#64748b"
C_TEXT      = "#e2e8f0"
C_DIM       = "#94a3b8"


def read_text(path, default=""):
    try:
        with open(path, "r", encoding="utf-8", errors="ignore") as f:
            return f.read().strip()
    except OSError:
        return default


def fmt_rate(bps):
    if bps < 1024:
        return f"{int(bps):>3d}B"
    if bps < 1024 * 1024:
        return f"{bps / 1024:4.1f}K"
    if bps < 1024 * 1024 * 1024:
        return f"{bps / (1024 * 1024):4.1f}M"
    return f"{bps / (1024 * 1024 * 1024):4.1f}G"


def chip(name, markup_text, instance="", bg=C_BG_CHIP, border=C_BORDER, urgent=False):
    return {
        "name": name,
        "instance": instance,
        "full_text": f" {markup_text} ",
        "markup": "pango",
        "background": bg,
        "border": border,
        "border_top": 1,
        "border_bottom": 2,
        "border_left": 1,
        "border_right": 1,
        "separator": False,
        "separator_block_width": 6,
        "urgent": urgent,
    }


RUNTIME_DIR = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
PID_FILE = os.path.join(RUNTIME_DIR, "sway-status-bar.pid")
MODE_FILE = os.path.join(RUNTIME_DIR, "sway-bar-verbosity")

VERBOSITY_MODES = (
    ("full",         "Full (all telemetry)"),
    ("normal",       "Normal (compact battery)"),
    ("brief",        "Brief (no IP or transfer rates)"),
    ("presentation", "Presentation (no network info)"),
    ("minimal",      "Minimal (time + battery + tray)"),
)


def spawn(cmd):
    subprocess.Popen(
        cmd,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
    )


class SystemMonitor:
    def __init__(self):
        self.prev_cpu = None
        self.prev_net = {}
        self.prev_net_t = time.monotonic()
        self.wifi_cache = {}
        self.wifi_t = 0.0
        self.vol_cache = (0, False)
        self.vol_t = 0.0
        self.profile_cache = "balanced"
        self.profile_t = 0.0
        self.cpu_thermal_path = self._find_cpu_thermal()
        self.bat_dir = self._find_battery()
        self.lock = threading.Lock()
        self.wakeup = threading.Event()
        self.hud_mode_names = ["ALL", "SEC", "ERR"]
        self.hud_mode_idx = 0
        self.verbosity_idx = self._load_verbosity()

    def _load_verbosity(self):
        saved = read_text(MODE_FILE)
        for i, (key, _) in enumerate(VERBOSITY_MODES):
            if key == saved:
                return i
        return 1  # default: normal

    def _save_verbosity(self):
        try:
            with open(MODE_FILE, "w", encoding="utf-8") as f:
                f.write(VERBOSITY_MODES[self.verbosity_idx][0])
        except OSError:
            pass

    @property
    def verbosity(self):
        return VERBOSITY_MODES[self.verbosity_idx][0]

    def cycle_verbosity(self):
        self.verbosity_idx = (self.verbosity_idx + 1) % len(VERBOSITY_MODES)
        key, desc = VERBOSITY_MODES[self.verbosity_idx]
        self._save_verbosity()
        spawn([
            "notify-send",
            "-h", "string:x-dunst-stack-tag:bar-mode",
            "-t", "2000",
            "Panel Verbosity",
            desc,
        ])
        self.wakeup.set()

    def _find_cpu_thermal(self):
        base = "/sys/class/thermal"
        best = None
        try:
            for entry in sorted(os.listdir(base)):
                if not entry.startswith("thermal_zone"):
                    continue
                tpath = os.path.join(base, entry, "type")
                vpath = os.path.join(base, entry, "temp")
                ztype = read_text(tpath)
                if ztype == "x86_pkg_temp":
                    return vpath
                if ztype in ("TCPU", "coretemp", "acpitz") and best is None:
                    best = vpath
        except OSError:
            pass
        return best

    def _find_battery(self):
        base = "/sys/class/power_supply"
        try:
            for name in sorted(os.listdir(base)):
                if name.startswith("BAT"):
                    return os.path.join(base, name)
        except OSError:
            pass
        return None

    def get_cpu_pct(self):
        line = read_text("/proc/stat").splitlines()
        if not line:
            return 0.0
        parts = [int(x) for x in line[0].split()[1:9]]
        idle = parts[3] + (parts[4] if len(parts) > 4 else 0)
        total = sum(parts)
        if self.prev_cpu is None:
            self.prev_cpu = (idle, total)
            return 0.0
        d_idle = idle - self.prev_cpu[0]
        d_total = total - self.prev_cpu[1]
        self.prev_cpu = (idle, total)
        if d_total <= 0:
            return 0.0
        return max(0.0, min(100.0, 100.0 * (1.0 - d_idle / d_total)))

    def get_cpu_temp(self):
        if not self.cpu_thermal_path:
            return None
        raw = read_text(self.cpu_thermal_path)
        try:
            return int(raw) / 1000.0
        except ValueError:
            return None

    def get_mem(self):
        info = {}
        for line in read_text("/proc/meminfo").splitlines():
            k, _, rest = line.partition(":")
            if k in ("MemTotal", "MemAvailable"):
                info[k] = int(rest.strip().split()[0]) * 1024
        total = info.get("MemTotal", 1)
        avail = info.get("MemAvailable", 0)
        used = max(0, total - avail)
        pct = 100.0 * used / total
        return used / (1024**3), total / (1024**3), pct

    def _refresh_wifi(self):
        now = time.monotonic()
        if now - self.wifi_t < 30.0:
            return
        self.wifi_t = now
        result = {}
        try:
            out = subprocess.check_output(
                ["nmcli", "-t", "-f", "active,ssid,signal,device", "dev", "wifi", "list", "--rescan", "no"],
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=1.0,
            )
            for line in out.splitlines():
                if not line.startswith("yes:"):
                    continue
                # Format: yes:SSID:SIGNAL:DEVICE (SSID may contain escaped \:)
                parts = re.split(r"(?<!\\):", line)
                if len(parts) >= 4:
                    ssid = parts[1].replace("\\:", ":")
                    sig = parts[2]
                    dev = parts[3]
                    result[dev] = (ssid, sig)
        except Exception:
            pass
        self.wifi_cache = result

    def _get_wifi_signals(self):
        """Read live Wi-Fi signal % directly from /proc/net/wireless (0 forks)."""
        sigs = {}
        for line in read_text("/proc/net/wireless").splitlines()[2:]:
            if ":" not in line:
                continue
            dev, rest = line.split(":", 1)
            toks = rest.split()
            if len(toks) >= 2:
                try:
                    # Link quality is 0..70 on nl80211 drivers
                    qual = float(toks[1].rstrip("."))
                    pct = max(0, min(100, int(round(qual * 100.0 / 70.0))))
                    sigs[dev.strip()] = str(pct)
                except ValueError:
                    pass
        return sigs

    def _get_ipv4_for_iface(self, sock, iface):
        """Zero-fork IPv4 lookup via SIOCGIFADDR ioctl."""
        try:
            ifreq = struct.pack("256s", iface.encode("utf-8")[:15])
            res = fcntl.ioctl(sock.fileno(), 0x8915, ifreq)  # SIOCGIFADDR
            return socket.inet_ntoa(res[20:24])
        except OSError:
            return None

    def _get_ipv4_map(self, ifaces):
        addrs = {}
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                for iface in ifaces:
                    ip = self._get_ipv4_for_iface(s, iface)
                    if ip:
                        addrs[iface] = ip
        except OSError:
            pass
        return addrs

    def _is_vpn_iface(self, iface, ipath):
        if iface.startswith(("tun", "tap", "wg", "tailscale", "ppp", "vpn", "nord", "mullvad", "proton", "cscotun", "ipsec", "xfrm")):
            return True
        if os.path.exists(os.path.join(ipath, "tun_flags")):
            return True
        uevent = read_text(os.path.join(ipath, "uevent"))
        for line in uevent.splitlines():
            if line in ("DEVTYPE=wireguard", "DEVTYPE=ppp", "DEVTYPE=xfrm"):
                return True
        arphrd = read_text(os.path.join(ipath, "type"))
        if arphrd in ("512", "65534"):  # ARPHRD_PPP, ARPHRD_NONE (tun/wireguard)
            return True
        return False

    def get_active_interfaces(self):
        self._refresh_wifi()
        wifi_sigs = self._get_wifi_signals()
        now = time.monotonic()
        dt = max(0.2, now - self.prev_net_t)
        self.prev_net_t = now

        active = []
        net_dir = "/sys/class/net"
        try:
            ifaces = sorted(os.listdir(net_dir))
        except OSError:
            ifaces = []

        cand = [i for i in ifaces if i != "lo" and not i.startswith(("veth", "br-", "virbr", "docker"))]
        ipv4_map = self._get_ipv4_map(cand)

        for iface in cand:
            ipath = os.path.join(net_dir, iface)
            oper = read_text(os.path.join(ipath, "operstate"))
            is_vpn = self._is_vpn_iface(iface, ipath)
            has_ip = iface in ipv4_map

            if oper != "up" and not (is_vpn and has_ip):
                continue

            rx_b = int(read_text(os.path.join(ipath, "statistics/rx_bytes"), "0") or 0)
            tx_b = int(read_text(os.path.join(ipath, "statistics/tx_bytes"), "0") or 0)
            prev = self.prev_net.get(iface)
            if prev:
                rx_rate = max(0.0, (rx_b - prev[0]) / dt)
                tx_rate = max(0.0, (tx_b - prev[1]) / dt)
            else:
                rx_rate = tx_rate = 0.0
            self.prev_net[iface] = (rx_b, tx_b)

            is_wifi = os.path.isdir(os.path.join(ipath, "wireless"))
            ssid, cached_sig = self.wifi_cache.get(iface, ("", ""))
            sig = wifi_sigs.get(iface, cached_sig)
            active.append({
                "iface": iface,
                "ip": ipv4_map.get(iface, "no-ip"),
                "rx": rx_rate,
                "tx": tx_rate,
                "is_wifi": is_wifi,
                "is_vpn": is_vpn,
                "ssid": ssid,
                "signal": sig,
            })
        return active

    def get_audio(self, force=False):
        now = time.monotonic()
        if not force and self.vol_t > 0.0 and now - self.vol_t < 60.0:
            return self.vol_cache
        self.vol_t = now
        try:
            out = subprocess.check_output(
                ["wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@"],
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=1.0,
            ).strip()
            m = re.search(r"Volume:\s*([0-9.]+)", out)
            vol = int(round(float(m.group(1)) * 100)) if m else 0
            muted = "[MUTED]" in out
            self.vol_cache = (vol, muted)
        except Exception:
            pass
        return self.vol_cache

    def get_power_profile(self, force=False):
        now = time.monotonic()
        if not force and self.profile_t > 0.0 and now - self.profile_t < 60.0:
            return self.profile_cache
        self.profile_t = now
        try:
            out = subprocess.check_output(
                ["powerprofilesctl", "get"],
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=1.0,
            ).strip()
            if out:
                self.profile_cache = out
        except Exception:
            pass
        return self.profile_cache

    def get_battery(self):
        if not self.bat_dir:
            return None
        status = read_text(os.path.join(self.bat_dir, "status"), "Unknown")
        cap = int(read_text(os.path.join(self.bat_dir, "capacity"), "0") or 0)
        energy_now = int(read_text(os.path.join(self.bat_dir, "energy_now"), "0") or 0)
        energy_full = int(read_text(os.path.join(self.bat_dir, "energy_full"), "0") or 0)
        power_now = int(read_text(os.path.join(self.bat_dir, "power_now"), "0") or 0)

        watts = power_now / 1_000_000.0 if power_now > 0 else 0.0
        eta = ""
        if power_now > 100_000:
            if status == "Discharging":
                hrs = energy_now / power_now
                h_i = int(hrs)
                m_i = int((hrs - h_i) * 60)
                eta = f"{h_i}h{m_i:02d}m"
            elif status == "Charging" and energy_full > energy_now:
                hrs = (energy_full - energy_now) / power_now
                h_i = int(hrs)
                m_i = int((hrs - h_i) * 60)
                eta = f"+{h_i}h{m_i:02d}m"
        return {
            "status": status,
            "cap": cap,
            "watts": watts,
            "eta": eta,
        }

    def build_blocks(self):
        blocks = []
        mode = self.verbosity  # full | normal | brief | presentation | minimal

        # 1. Active Network Interfaces Stats (full, normal, brief)
        if mode in ("full", "normal", "brief"):
            ifaces = self.get_active_interfaces()
            if not ifaces:
                blocks.append(chip(
                    "net",
                    f"<span foreground='{C_RED}'>{ICON_OFFLINE} OFFLINE</span>",
                    border=C_RED,
                    urgent=False,
                ))
            else:
                compact_net = (mode == "brief")
                for info in ifaces:
                    ip_part = "" if compact_net else f" <span foreground='{C_DIM}'>{h(info['ip'])}</span>"
                    if info["is_vpn"]:
                        icon, ic = ICON_VPN, C_GREEN
                        label = f"{h(info['iface'])}" if compact_net else f"{h(info['iface'])} {h(info['ip'])}"
                    elif info["is_wifi"]:
                        icon, ic = ICON_WIFI, C_CYAN
                        ssid_str = f" {h(info['ssid'])}" if info["ssid"] else ""
                        sig_str = f" {h(info['signal'])}%" if info["signal"] else ""
                        label = f"{h(info['iface'])}{ssid_str}{sig_str}{ip_part}"
                    else:
                        icon, ic = ICON_ETH, C_BLUE
                        label = f"{h(info['iface'])}{ip_part}"

                    if compact_net:
                        txt = f"<span foreground='{ic}'>{icon}</span> <span foreground='{C_TEXT}'>{label}</span>"
                    else:
                        rx_c = C_GREEN if info["rx"] > 200_000 else C_CYAN
                        tx_c = C_AMBER if info["tx"] > 100_000 else C_BLUE
                        rates = (
                            f"<span foreground='{rx_c}'>▼{fmt_rate(info['rx'])}</span> "
                            f"<span foreground='{tx_c}'>▲{fmt_rate(info['tx'])}</span>"
                        )
                        txt = f"<span foreground='{ic}'>{icon}</span> <span foreground='{C_TEXT}'>{label}</span>  {rates}"
                    blocks.append(chip("net", txt, instance=info["iface"], border=C_GREEN if info["is_vpn"] else C_BORDER))

        # 2. CPU & Temp, 3. RAM, 4. Audio (all except minimal)
        if mode != "minimal":
            cpu = self.get_cpu_pct()
            temp = self.get_cpu_temp()
            cpu_c = C_RED if cpu >= 80 else (C_AMBER if cpu >= 50 else C_CYAN)
            temp_str = ""
            if temp is not None:
                tc = C_RED if temp >= 80 else (C_AMBER if temp >= 65 else C_DIM)
                temp_str = f" <span foreground='{tc}'>{ICON_TEMP}{int(round(temp))}°C</span>"
            blocks.append(chip(
                "cpu",
                f"<span foreground='{cpu_c}'>{ICON_CPU} {cpu:4.1f}%</span>{temp_str}",
            ))

            used_g, total_g, mem_pct = self.get_mem()
            mem_c = C_RED if mem_pct >= 85 else (C_AMBER if mem_pct >= 65 else C_BLUE)
            blocks.append(chip(
                "mem",
                f"<span foreground='{mem_c}'>{ICON_RAM}</span> <span foreground='{C_TEXT}'>{used_g:.1f}/{total_g:.0f}G</span>",
            ))

            vol, muted = self.get_audio()
            if muted:
                aud_txt = f"<span foreground='{C_MUTED}'>{ICON_VOL_MUTE} MUTE</span>"
            else:
                icon = ICON_VOL_HI if vol >= 50 else ICON_VOL_LO
                aud_txt = f"<span foreground='{C_CYAN}'>{icon}</span> <span foreground='{C_TEXT}'>{vol}%</span>"
            blocks.append(chip("audio", aud_txt))

        # 5. Battery Status (all modes; bracketed telemetry only in full)
        bat = self.get_battery()
        if bat:
            cap = bat["cap"]
            st = bat["status"]
            if st == "Charging":
                icon = f"{ICON_BOLT}"
                bc = C_GREEN
            elif st in ("Full", "Not charging"):
                icon = ICON_PLUG
                bc = C_GREEN
            else:
                if cap >= 85:
                    icon, bc = ICON_BAT_4, C_GREEN
                elif cap >= 60:
                    icon, bc = ICON_BAT_3, C_CYAN
                elif cap >= 35:
                    icon, bc = ICON_BAT_2, C_BLUE
                elif cap >= 18:
                    icon, bc = ICON_BAT_1, C_AMBER
                else:
                    icon, bc = ICON_BAT_0, C_RED

            extra_s = ""
            if mode == "full":
                extra = []
                if bat["watts"] > 0.1:
                    extra.append(f"{bat['watts']:.1f}W")
                if bat["eta"]:
                    extra.append(bat["eta"])
                prof = self.get_power_profile()
                p_tag = {"performance": "PRF", "balanced": "BAL", "power-saver": "SAV"}.get(prof, "")
                if p_tag:
                    extra.append(p_tag)
                if extra:
                    extra_s = f" <span foreground='{C_DIM}'>({' '.join(extra)})</span>"

            urgent = (st == "Discharging" and cap <= 15)
            blocks.append(chip(
                "battery",
                f"<span foreground='{bc}'><b>{icon} {cap}%</b></span>{extra_s}",
                border=C_RED if urgent else (C_GREEN if st == "Charging" else C_BORDER),
                urgent=urgent,
            ))

        # 6. HUD quick toggle / log filter button (all except minimal)
        if mode != "minimal":
            mode_lbl = self.hud_mode_names[self.hud_mode_idx]
            blocks.append(chip(
                "hud",
                f"<span foreground='{C_CYAN}'>{ICON_HUD}</span> <span foreground='{C_DIM}'>HUD:{mode_lbl}</span>",
                bg=C_BG_ACCENT,
            ))

        # 7. Clock (time-only in minimal; date + time otherwise; %H:%M for low wakeups)
        clk_s = time.strftime("%H:%M")
        if mode == "minimal":
            clk_markup = f"<span foreground='{C_TEXT}'><b>{ICON_CLOCK} {clk_s}</b></span>"
        else:
            now_s = time.strftime("%a %d %b")
            clk_markup = f"<span foreground='{C_CYAN}'>{ICON_CAL} {now_s}</span>  <span foreground='{C_TEXT}'><b>{ICON_CLOCK} {clk_s}</b></span>"
        blocks.append(chip(
            "clock",
            clk_markup,
            bg=C_BG_ACCENT,
            border=C_CYAN,
        ))

        return blocks

    def handle_click(self, ev):
        name = ev.get("name", "")
        btn = ev.get("button", 1)

        if name == "audio":
            if btn == 1:
                spawn(["wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"])
            elif btn == 3:
                spawn(["swaymsg", "-q", "exec", "pavucontrol"])
                return
            elif btn == 4:
                spawn(["wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SINK@", "5%+"])
            elif btn == 5:
                spawn(["wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%-"])
            time.sleep(0.05)
            self.get_audio(force=True)
            self.wakeup.set()

        elif name == "net":
            if btn == 1:
                spawn(["swaymsg", "-q", "exec", "nm-connection-editor"])
            elif btn == 3:
                out = subprocess.getoutput("ip -br addr; echo ''; ss -tuln | head -n 12")
                spawn(["notify-send", "-t", "7000", "Network Interfaces & Listening Ports", out])

        elif name in ("cpu", "mem"):
            if btn == 1:
                spawn(["swaymsg", "-q", "exec", "foot --app-id=float-ops -T 'System Monitor' htop"])

        elif name == "battery":
            if btn == 1:
                order = ["power-saver", "balanced", "performance"]
                cur = self.get_power_profile(force=True)
                nxt = order[(order.index(cur) + 1) % len(order)] if cur in order else "balanced"
                subprocess.run(
                    ["powerprofilesctl", "set", nxt],
                    stdin=subprocess.DEVNULL,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                self.get_power_profile(force=True)
                spawn(["notify-send", "-t", "2500", "Power Profile", f"Switched to: {nxt}"])
                self.wakeup.set()
            elif btn == 3:
                bat = self.get_battery()
                if bat:
                    msg = f"Status: {bat['status']}\nCharge: {bat['cap']}%\nPower: {bat['watts']:.2f} W\nETA: {bat['eta'] or 'N/A'}\nProfile: {self.get_power_profile()}"
                    spawn(["notify-send", "-t", "5000", "Battery Telemetry", msg])

        elif name == "hud":
            if btn == 1:
                spawn(["pkill", "-USR1", "cyberpunk-hud"])
            elif btn == 3:
                self.hud_mode_idx = (self.hud_mode_idx + 1) % len(self.hud_mode_names)
                spawn(["pkill", "-USR2", "cyberpunk-hud"])
                self.wakeup.set()

        elif name == "clock":
            if btn == 1:
                spawn(["swaymsg", "-q", "exec", "gnome-calendar"])
            elif btn == 3:
                self.cycle_verbosity()


def click_listener(mon):
    while True:
        try:
            line = sys.stdin.readline()
            if not line:
                break
            line = line.strip().lstrip(",")
            if not line or line in ("[", "]"):
                continue
            ev = json.loads(line)
            with mon.lock:
                mon.handle_click(ev)
        except Exception:
            continue


def _set_pdeathsig():
    """Ensure child process receives SIGTERM immediately if parent exits."""
    try:
        ctypes.CDLL("libc.so.6").prctl(1, signal.SIGTERM)
    except Exception:
        pass


def audio_listener(mon):
    """Event-driven PipeWire/PulseAudio sink watcher (0% idle CPU, instant updates)."""
    while True:
        try:
            proc = subprocess.Popen(
                ["pactl", "subscribe"],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                preexec_fn=_set_pdeathsig,
            )
            for line in proc.stdout:
                if "on sink" in line or "on server" in line:
                    with mon.lock:
                        mon.get_audio(force=True)
                    mon.wakeup.set()
            proc.wait()
        except Exception:
            pass
        time.sleep(5.0)


def main():
    signal.signal(signal.SIGPIPE, signal.SIG_DFL)
    try:
        with open(PID_FILE, "w", encoding="utf-8") as f:
            f.write(str(os.getpid()))
    except OSError:
        pass

    mon = SystemMonitor()

    def on_usr1(_signum, _frame):
        mon.cycle_verbosity()

    def on_usr2(_signum, _frame):
        mon.verbosity_idx = mon._load_verbosity()
        mon.wakeup.set()

    signal.signal(signal.SIGUSR1, on_usr1)
    signal.signal(signal.SIGUSR2, on_usr2)

    # i3bar JSON protocol header
    sys.stdout.write(json.dumps({"version": 1, "click_events": True}) + "\n[\n")
    sys.stdout.flush()

    threading.Thread(target=click_listener, args=(mon,), daemon=True).start()
    threading.Thread(target=audio_listener, args=(mon,), daemon=True).start()

    first = True
    while True:
        with mon.lock:
            blocks = mon.build_blocks()
        prefix = "" if first else ","
        first = False
        sys.stdout.write(prefix + json.dumps(blocks) + "\n")
        sys.stdout.flush()
        mon.wakeup.wait(2.0)
        mon.wakeup.clear()


if __name__ == "__main__":
    main()
