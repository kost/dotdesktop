#!/usr/bin/env bash
# Cycle panel verbosity (Full -> Normal -> Brief -> Presentation -> Minimal)
# Works for whichever bar is enabled in ~/.config/sway/config (waybar or swaybar).

PID_FILE="${XDG_RUNTIME_DIR:-/tmp}/sway-status-bar.pid"

if pgrep -x waybar >/dev/null 2>&1; then
  /usr/bin/python3 - << 'EOF'
import os, sys
sys.path.insert(0, os.path.expanduser("~/.config/sway/scripts"))
import status_bar as sb
mon = sb.SystemMonitor()
mon.cycle_verbosity()
EOF
  swaymsg -q exec "$HOME/.config/sway/scripts/start_waybar.sh"
elif [[ -f "$PID_FILE" ]]; then
  kill -USR1 "$(cat "$PID_FILE" 2>/dev/null)" 2>/dev/null || true
fi
