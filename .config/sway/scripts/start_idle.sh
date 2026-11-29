#!/usr/bin/env bash
# Restart swayidle cleanly: auto-lock at 5 min, displays off at 10 min, lock before sleep.
pkill -x swayidle 2>/dev/null || true
sleep 0.1
exec swayidle -w \
  timeout 300 "$HOME/.config/sway/scripts/lock.sh" \
  timeout 600 'swaymsg "output * power off"' resume 'swaymsg "output * power on"' \
  before-sleep "$HOME/.config/sway/scripts/lock.sh" \
  lock "$HOME/.config/sway/scripts/lock.sh"
