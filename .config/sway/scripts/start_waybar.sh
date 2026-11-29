#!/usr/bin/env bash
# Start/reload Waybar using the currently selected verbosity mode.
MODE_FILE="${XDG_RUNTIME_DIR:-/tmp}/sway-bar-verbosity"
MODE="normal"
[[ -f "$MODE_FILE" ]] && MODE="$(cat "$MODE_FILE")"
CFG="$HOME/.config/sway/waybar/mode-${MODE}.jsonc"
[[ -f "$CFG" ]] || CFG="$HOME/.config/sway/waybar/mode-normal.jsonc"

pkill -x waybar 2>/dev/null || true
sleep 0.1
exec waybar -c "$CFG" -s "$HOME/.config/sway/waybar/style.css"
