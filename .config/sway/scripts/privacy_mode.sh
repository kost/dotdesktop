#!/usr/bin/env bash
# Toggle Privacy Mode (Mod + j):
#   ON  -> hides background Cyberpunk Conky HUD & live log tail, switches panel to Presentation mode
#   OFF -> restores previous panel verbosity mode and restarts background HUD (if it was active)

RUNTIME="${XDG_RUNTIME_DIR:-/tmp}"
ACTIVE_FILE="$RUNTIME/sway-privacy-active"
PREV_MODE_FILE="$RUNTIME/sway-privacy-prev-mode"
PREV_HUD_FILE="$RUNTIME/sway-privacy-prev-hud"
MODE_FILE="$RUNTIME/sway-bar-verbosity"
BAR_PID_FILE="$RUNTIME/sway-status-bar.pid"

apply_panel_mode() {
  local mode="$1"
  echo "$mode" > "$MODE_FILE"
  if pgrep -x waybar >/dev/null 2>&1; then
    swaymsg -q exec "$HOME/.config/sway/scripts/start_waybar.sh"
  elif [[ -f "$BAR_PID_FILE" ]]; then
    kill -USR2 "$(cat "$BAR_PID_FILE" 2>/dev/null)" 2>/dev/null || true
  fi
}

if [[ -f "$ACTIVE_FILE" ]]; then
  # Turn Privacy Mode OFF -> restore previous state
  rm -f "$ACTIVE_FILE"
  PREV_MODE="normal"
  [[ -f "$PREV_MODE_FILE" ]] && PREV_MODE="$(cat "$PREV_MODE_FILE")"
  apply_panel_mode "$PREV_MODE"

  PREV_HUD="1"
  [[ -f "$PREV_HUD_FILE" ]] && PREV_HUD="$(cat "$PREV_HUD_FILE")"
  if [[ "$PREV_HUD" == "1" ]]; then
    swaymsg -q exec "$HOME/.config/sway/scripts/start_hud.sh"
  fi

  notify-send -h string:x-dunst-stack-tag:privacy-mode -t 2200 \
    "Privacy Mode: OFF" "Restored HUD & panel ($PREV_MODE)"
else
  # Turn Privacy Mode ON -> save state, hide HUD, set panel to presentation
  CUR_MODE="normal"
  [[ -f "$MODE_FILE" ]] && CUR_MODE="$(cat "$MODE_FILE")"
  echo "$CUR_MODE" > "$PREV_MODE_FILE"

  if pgrep -x cyberpunk-hud >/dev/null 2>&1; then
    echo "1" > "$PREV_HUD_FILE"
    pkill -x cyberpunk-hud 2>/dev/null || true
  else
    echo "0" > "$PREV_HUD_FILE"
  fi

  touch "$ACTIVE_FILE"
  apply_panel_mode "presentation"

  notify-send -h string:x-dunst-stack-tag:privacy-mode -t 2200 \
    "Privacy Mode: ON" "HUD & logs hidden · Panel set to Presentation"
fi
