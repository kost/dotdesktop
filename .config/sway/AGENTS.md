# AGENTS.md — Cyberpunk Sway Configuration

Guidance for AI coding agents working in `~/.config/sway`.

## Repository Overview

Standalone Git repository (`main` branch) for a **Cyberpunk**-themed Sway desktop on Ubuntu 24.04 (Wayland).

```text
~/.config/sway/
├── config                          # Main Sway config (keybindings, gaps, outputs, autostart)
├── bar-waybar.conf                 # Waybar panel include (active default)
├── bar-swaybar.conf                # Lightweight swaybar include (optional alternative)
├── wallpaper.png                   # 1920x1080 default wallpaper (low swaybg RAM)
├── wallpaper-4k.png                # 3840x2160 master wallpaper
├── waybar/
│   ├── base.jsonc                  # Shared Waybar native C++ modules + dbusmenu tray
│   ├── mode-{full,normal,brief,presentation,minimal}.jsonc
│   └── style.css                   # Cyberpunk Waybar stylesheet
├── scripts/
│   ├── status_bar.py               # swaybar i3bar JSON v1 engine + shared SystemMonitor
│   ├── waybar_module.py            # Waybar custom/* JSON runner (imports status_bar.py)
│   ├── start_waybar.sh             # Starts/reloads Waybar with active verbosity mode
│   ├── cycle_verbosity.sh          # Cycles Full -> Normal -> Brief -> Presentation -> Minimal
│   ├── start_hud.sh                # Restarts cyberpunk-hud cleanly
│   ├── start_idle.sh               # Restarts swayidle (5m lock / 10m DPMS off)
│   ├── lock.sh                     # Idempotent themed swaylock wrapper
│   ├── media.sh                    # wpctl audio + logind brightness with dunst OSD
│   ├── display_mode.py             # Cycles external display: Right -> Left -> Mirror (wl-mirror)
│   ├── privacy_mode.sh             # Mod+j: hides HUD/logs + sets panel to Presentation
│   ├── generate_wallpaper.py       # Procedural Cairo generator (4K + 1080p)
│   └── cheatsheet.sh               # Mod+F1 keybindings popup
└── hud/
    ├── cyberpunk-hud.c             # Native Wayland wlr-layer-shell (LAYER_BOTTOM) Cairo+Pango HUD
    ├── wlr-layer-shell-unstable-v1.xml
    └── Makefile                    # Builds hud/cyberpunk-hud (gitignored binary + protocol code)
```

Related configs outside this repo (keep theme/palette in sync when relevant):
- `~/.config/kitty/kitty.conf` (default terminal `Mod+Return` & Quake scratchpad ``Mod+` ``)
- `~/.config/foot/foot.ini` (`Mod+Shift+Return` & floating `htop`/cheatsheet popups)
- `~/.config/dunst/dunstrc` (notifications + OSD progress bars)
- `~/.config/conky/cyberpunk.conf` (standalone Lua Conky config)

## Critical Invariants & Pitfalls

1. **Always use `/usr/bin/python3`**, never `python3` from `PATH` — `pyenv` shims may lack system packages (`python3-cairo`, etc.).
2. **Never leak stdout in `scripts/status_bar.py`:** `swaybar` reads i3bar JSON from `stdout`. Every child command must use `spawn()` (`stdin/stdout/stderr=DEVNULL`, `start_new_session=True`) and `swaymsg -q`.
3. **Prevent orphaned watchers:** Long-lived child processes spawned from Python (e.g. `pactl subscribe` in `status_bar.py`) must set Linux `PR_SET_PDEATHSIG` (`SIGTERM`) via `ctypes` `preexec_fn`.
4. **Spawn persistent daemons via `swaymsg -q exec`** (not `cmd &` inside a short-lived script) so Sway owns the process cleanly.
5. **Keep HUD binary name ≤ 15 chars:** Linux truncates `/proc/<pid>/comm` at 15 chars; `cyberpunk-hud` (13 chars) ensures `pkill -x` / `pgrep -x` matches reliably.
6. **Waybar `0.9.24` (Ubuntu 24.04) quirks:**
   - `clock.format` receives a single `fmt` time argument — multiple placeholders **must** be indexed (`{0:%a %d %b}`, `{0:%H:%M}`).
   - Waybar spawns each `custom/*` script **once per connected monitor**. Prefer native C++ modules (`cpu`, `temperature`, `memory`, `pulseaudio`, `battery`) and one-shot `signal` modules (`custom/hud` uses `interval: "once"`, `signal: 9`).
   - `swaybar` does not implement `com.canonical.dbusmenu`, so `nm-applet --indicator` dropdown menus only work under Waybar.
7. **Sysfs-based VPN detection:** Detect VPN interfaces in both `status_bar.py` and `hud/cyberpunk-hud.c` using kernel sysfs (`DEVTYPE=wireguard|ppp|xfrm`, `tun_flags`, `type` `512`/`65534`) in addition to name prefixes so custom-named WireGuard/OpenVPN/OpenFortiVPN tunnels (e.g. `dx`, `du`) are always recognized.
8. **Zero-fork telemetry:** Keep `status_bar.py` / `waybar_module.py` fast by reading `/proc`, `/sys`, `/proc/net/wireless`, and `SIOCGIFADDR` ioctl directly instead of polling `ip`/`wpctl`/`nmcli` every tick.
9. **Branding & naming:** Use **cyberpunk** terminology throughout
10. **Intentional keybinding overrides (do not revert to default vim navigation):**
    - `Mod + l` = lock screen (`swaylock`)
    - `Mod + k` = cycle external display (`Right` / `Left` / `Mirror`)
    - `Mod + j` = toggle Privacy Mode (hide HUD + `Presentation` panel)
    - `Mod + q` = kill focused window; `Mod + Shift + q` = immediate `exit` (no confirmation)
    - `Mod + Arrows` = focus navigation

## Theme Palette

| Role | Hex |
|---|---|
| Obsidian BG | `#0b0f17` |
| Surface / Accent BG | `#111827` / `#162235` |
| Border | `#1e3a5f` |
| Primary Cyan | `#00e5ff` |
| Electric Blue | `#38bdf8` |
| Neon Emerald (VPN / Charging / OK) | `#00ff9d` |
| Tactical Amber (Warning / TX) | `#ff9f1c` |
| Crimson Alert (Critical / Error) | `#ff2a55` |
| Primary / Dim Text | `#e2e8f0` / `#94a3b8` / `#64748b` |

## Validation & Workflow

Always validate before committing:

```bash
# 1. Validate Sway config syntax
sway -C -c ~/.config/sway/config

# 2. Rebuild HUD after editing hud/cyberpunk-hud.c
make -C ~/.config/sway/hud

# 3. Optional: render static HUD preview without affecting live session
~/.config/sway/hud/cyberpunk-hud --preview /tmp/hud-preview.png

# 4. Validate Waybar config for errors
timeout 1.5 waybar -c ~/.config/sway/waybar/mode-normal.jsonc -s ~/.config/sway/waybar/style.css -l error

# 5. Reload live Sway session
swaymsg reload
```

When adding or changing keybindings, panel click actions, or required apt packages, keep `scripts/cheatsheet.sh` and `README.md` updated in the same commit.
