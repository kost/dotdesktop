#!/usr/bin/env bash
# Restart the native Wayland Cyberpunk Conky + Log Tail background HUD cleanly.
pkill -x cyberpunk-hud 2>/dev/null || true
sleep 0.15
if [[ -x "$HOME/.config/sway/hud/cyberpunk-hud" ]]; then
  exec "$HOME/.config/sway/hud/cyberpunk-hud"
fi
