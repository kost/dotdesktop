# Cyberpunk Sway Setup

A cohesive **Cyberpunk / Midnight Tactical** Sway desktop configuration featuring an interactive bottom telemetry panel, a custom 4K procedural wallpaper, translucent `foot` terminals, styled `dunst` notifications, and a native Wayland (`wlr-layer-shell`) background HUD combining **Cyberpunk-style Conky telemetry** with a **live `root-tail`-style log stream**.

---

## Directory Structure

```text
~/.config/sway/
├── config                                # Main Sway configuration
├── bar-waybar.conf                       # Waybar bottom panel include (default)
├── bar-swaybar.conf                      # swaybar bottom panel include (lightweight alternative)
├── README.md                             # This documentation
├── wallpaper.png                         # Custom 1080p Cyberpunk wallpaper (default, low swaybg RAM)
├── wallpaper-4k.png                      # Full 4K (3840x2160) version of the wallpaper
├── scripts/
│   ├── status_bar.py                     # swaybar bottom panel (i3bar JSON v1 + Pango + click events)
│   ├── waybar_module.py                  # Waybar custom/* JSON runner (shares status_bar.py engine)
│   ├── start_waybar.sh                   # Starts/reloads Waybar with active verbosity mode
│   ├── cycle_verbosity.sh                # Unified verbosity switcher for both swaybar & waybar
│   ├── display_mode.py                   # Cycle external display layout (Right/Left/Mirror, Mod+k)
│   ├── privacy_mode.sh                   # Toggle Privacy Mode: hide HUD + Presentation bar (Mod+j)
│   ├── generate_wallpaper.py             # Procedural 4K Cairo wallpaper generator
│   ├── start_hud.sh                      # Cleanly restarts cyberpunk-hud on Sway reload
│   ├── start_idle.sh                     # Cleanly restarts swayidle (5m lock / 10m DPMS off)
│   ├── lock.sh                           # Cyberpunk themed swaylock wrapper
│   ├── media.sh                          # Volume/mic/brightness OSD helper (wpctl + logind + dunst)
│   └── cheatsheet.sh                     # Interactive keybindings reference (Mod+F1)
├── waybar/
│   ├── base.jsonc                        # Shared Waybar native C++ module config (dbusmenu tray)
│   ├── mode-*.jsonc                      # 5 verbosity layouts (full/normal/brief/presentation/minimal)
│   └── style.css                         # Matching Cyberpunk Waybar stylesheet
└── hud/
    ├── cyberpunk-hud.c                   # Native Wayland LAYER_BOTTOM Cairo+Pango HUD
    ├── cyberpunk-hud                     # Compiled HUD binary
    ├── Makefile                          # Build file for cyberpunk-hud
    └── wlr-layer-shell-unstable-v1.xml   # wlroots layer-shell protocol definition

~/.config/conky/cyberpunk.conf                 # Modernized standalone Lua Conky config (wlo1, BAT0)
~/.config/foot/foot.ini                   # Matching translucent foot terminal (alpha=0.88)
~/.config/dunst/dunstrc                   # Matching obsidian/cyan dunst notification theme
```

---

## Components

### 1. Bottom Telemetry Panel (`waybar` default / `swaybar` optional)
Defaults to **Waybar** (`include ~/.config/sway/bar-waybar.conf` — native C++ modules + GTK3 `dbusmenu` tray for `nm-applet --indicator`). To use lightweight **`swaybar`** instead, swap the commented `include` line at the bottom of `~/.config/sway/config` (`bar-swaybar.conf`) and reload Sway (`Mod + Shift + c`):
- **Active Network Interfaces**: Dynamically detects all active `UP` and VPN (`tun*`, `wg*`, `tailscale*`, `ppp*`) interfaces, showing Wi-Fi SSID & signal strength, IPv4 address, and live `▼ RX / ▲ TX` throughput.
- **CPU & Thermals**: Aggregate CPU utilization and `x86_pkg_temp` package temperature.
- **Memory**: Used / total RAM in GiB.
- **Audio**: PipeWire/WirePlumber (`wpctl`) sink volume and mute state.
- **Battery**: Dynamic charge icon, percentage (urgent alert at `<= 15%`), live power draw (`W`), remaining/to-full ETA, and active `power-profiles-daemon` profile (`SAV` / `BAL` / `PRF`).
- **HUD Control Chip**: Quick toggle and log filter switcher.
- **Date, Clock & System Tray**.

#### Panel Verbosity Modes (`Mod + Shift + b` or Right-Click Clock)
| Mode | Displayed Modules |
|---|---|
| **Full** | Network interfaces (IP + RX/TX), CPU/Temp, RAM, Audio, Battery with `(W ETA Profile)`, HUD, Date & Time, Tray |
| **Normal** *(default)* | Same as Full, minus battery telemetry in brackets |
| **Brief** | Same as Normal, minus IP addresses and RX/TX transfer indicators |
| **Presentation** | Same as Brief, minus Network info (safe for screen sharing) |
| **Minimal** | Time, compact Battery, and Tray only |

#### Panel Mouse Actions
| Module | Left Click | Right Click / Scroll |
|---|---|---|
| **Network** | Open `nm-connection-editor` | Notification with IP addresses & listening ports |
| **CPU / RAM** | Open floating `htop` | — |
| **Audio** | Toggle mute | Right-click: open `pavucontrol` · Scroll: volume ±5% |
| **Battery** | Cycle power profile (`power-saver` → `balanced` → `performance`) | Detailed battery telemetry notification |
| **HUD** | Toggle background HUD visibility (`SIGUSR1`) | Cycle log filter mode (`SIGUSR2`) |
| **Clock** | Open `gnome-calendar` | Cycle panel verbosity (`Full` → `Normal` → `Brief` → `Presentation` → `Minimal`) |

---

### 2. Native Wayland Cyberpunk Conky HUD & Live Log Tail (`hud/cyberpunk-hud`)
Because X11 `conky` and `root-tail` cannot draw behind Wayland windows in Sway, `cyberpunk-hud` uses `zwlr_layer_shell_v1` on `LAYER_BOTTOM` with an empty input region (fully click-through, zero focus stealing, multi-monitor + HiDPI aware):

- **Right Panel (Cyberpunk Conky Telemetry)**:
  - Hostname, kernel, architecture, uptime, load averages, running/total processes, digital clock.
  - CPU model, live rolling Cairo sparkline graph, per-core bars (`C0`–`C7`), CPU/NVMe/Wi-Fi temperatures.
  - RAM, Swap, and `/` root disk usage bars.
  - Dynamic active network interfaces with IPv4, Wi-Fi SSID/signal, live & total RX/TX, plus dual RX/TX sparkline graphs.
  - Battery status, wattage, ETA, power profile, and charge bar.
  - Top CPU and MEM processes with Cyberpunk severity coloring.
  - **NetSec TCP Sockets**: `LISTEN` / `ESTAB` / `TIME_WAIT` counts, active listening ports, and established outbound/inbound endpoints.
- **Left Background (Live Log Tail)**:
  - Streams `journalctl -f` (falls back to `tail -F /var/log/{syslog,auth.log,kern.log}`) with syntax-highlighted timestamps, daemon tags, and severity colors.
  - Smooth top-edge alpha fade, automatic XWayland `xkbcomp` noise filtering, and consecutive duplicate collapsing (`[xN]`).
  - Three filter modes: `ALL`, `SEC/AUTH/KERN`, and `WARN/ERR`.

#### Signals & CLI
```bash
# Toggle visibility on/off
pkill -USR1 cyberpunk-hud

# Cycle log filter (ALL -> SEC/AUTH/KERN -> WARN/ERR)
pkill -USR2 cyberpunk-hud

# Render a 1440x872 static PNG preview composited over wallpaper.png
~/.config/sway/hud/cyberpunk-hud --preview /tmp/hud-preview.png
```

---

### 3. Standalone Conky Config (`~/.config/conky/cyberpunk.conf`)
A modernized Lua Conky configuration tailored to this hardware (`wlo1`, `BAT0`, `x86_pkg_temp`, `tcp_portmon`, and syslog tail) is available if you ever want to run Conky standalone:
```bash
conky -c ~/.config/conky/cyberpunk.conf
```

---

## Keybindings (`$mod` = Super / Logo)

### Core & Extras
| Binding | Action |
|---|---|
| `Mod + Return` | Launch `kitty` terminal |
| `Mod + Shift + Return` | Launch translucent `foot` terminal |
| `Mod + d` | Launch `wmenu` app launcher (`ops> `) |
| ``Mod + ` `` *(grave)* | Toggle Quake-style dropdown `kitty` Ops scratchpad terminal |
| `Mod + F1` | Open interactive keybindings cheatsheet |
| `Mod + q` | Kill focused window |
| `Mod + Shift + q` | Exit Sway session immediately (no confirmation) |
| `Mod + Shift + c` | Reload Sway config (restarts bar, HUD, and dunst) |
| `Mod + Shift + e` | Exit Sway session confirmation |
| `Mod + l` | Lock screen immediately via `swaylock` (auto-locks after 5 min, displays off after 10 min) |
| `Mod + k` | Cycle external display mode (`Right` → `Left` → `Mirror` via `wl-mirror`) |
| `Mod + j` | Toggle **Privacy Mode** (hides background Conky HUD & log tail, switches panel to `Presentation`, restores on second press) |
| `Mod + Shift + p` | Power mode: `[l]ock` `[e]xit` `[s]uspend` `[r]eboot` `[p]oweroff` |

### Background HUD & Panel Controls
| Binding | Action |
|---|---|
| `Mod + Shift + t` | Toggle background Cyberpunk Conky HUD & Log Tail on/off |
| `Mod + Shift + g` | Cycle live log tail filter (`ALL` → `SEC/AUTH/KERN` → `WARN/ERR`) |
| `Mod + Shift + b` | Cycle bottom panel verbosity (`Full` → `Normal` → `Brief` → `Presentation` → `Minimal`) |

### Windows, Workspaces & Layouts
| Binding | Action |
|---|---|
| `Mod + Arrows` | Move focus |
| `Mod + Shift + h/j/k/l` or Arrows | Move window |
| `Mod + 1..0` | Switch to workspace 1–10 |
| `Mod + Shift + 1..0` | Move focused container to workspace 1–10 |
| `Mod + [` / `Mod + ]` | Switch to previous / next workspace |
| `Mod + b` / `Mod + v` | Split horizontal / vertical |
| `Mod + s` / `Mod + w` / `Mod + e` | Stacking / Tabbed / Toggle split layout |
| `Mod + f` | Toggle fullscreen |
| `Mod + Shift + Space` | Toggle floating |
| `Mod + Space` | Switch focus between tiling and floating layers |
| `Mod + a` | Focus parent container |
| `Mod + r` | Enter `RESIZE` mode (`h/j/k/l` or arrows, `Esc`/`Enter` to exit) |
| `Mod + Shift + -` / `Mod + -` | Move to / cycle scratchpad |

### Hardware Keys
- `XF86AudioRaiseVolume` / `XF86AudioLowerVolume` / `XF86AudioMute` / `XF86AudioMicMute`: PipeWire audio controls with `dunst` OSD progress bar.
- `XF86MonBrightnessUp` / `XF86MonBrightnessDown`: Backlight control via `systemd-logind` (`SetBrightness`) with `dunst` OSD progress bar.

---

## Requirements & Installation (Ubuntu / Debian)

Install all runtime, font, panel, and Wayland HUD build packages in one command:

```bash
sudo apt-get update && sudo apt-get install -y sway swaybg swayidle swaylock waybar wl-mirror wmenu kitty foot dunst diodon libnotify-bin wireplumber pulseaudio-utils pavucontrol network-manager network-manager-gnome power-profiles-daemon htop iproute2 python3 python3-cairo fonts-font-awesome fonts-ubuntu build-essential pkg-config libwayland-dev libwayland-bin wayland-protocols libcairo2-dev libpango1.0-dev gnome-calendar conky-all
```

> **Note:** `gnome-calendar` (clock left-click) and `conky-all` (standalone `~/.config/conky/cyberpunk.conf`) are optional. Your user should also be in the `adm` or `systemd-journal` group for full live log tailing without `sudo`.

After cloning/copying `~/.config/sway` onto a fresh machine, build the Wayland HUD (and optionally regenerate the 4K wallpaper):

```bash
make -C ~/.config/sway/hud
/usr/bin/python3 ~/.config/sway/scripts/generate_wallpaper.py
```

---

## Maintenance & Customization

### Rebuild the Wayland HUD
After editing `~/.config/sway/hud/cyberpunk-hud.c`:
```bash
make -C ~/.config/sway/hud
~/.config/sway/scripts/start_hud.sh &
```

### Regenerate Wallpaper
Edit colors or geometry in `~/.config/sway/scripts/generate_wallpaper.py`, then run:
```bash
/usr/bin/python3 ~/.config/sway/scripts/generate_wallpaper.py
swaymsg reload
```

### Validate Sway Config Before Reloading
```bash
sway -C -c ~/.config/sway/config
```
