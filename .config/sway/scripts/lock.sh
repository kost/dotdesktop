#!/usr/bin/env bash
# Cyberpunk styled swaylock (idempotent: skip if already locked)
pgrep -x swaylock >/dev/null && exit 0

exec swaylock -f \
  --image "$HOME/.config/sway/wallpaper.png" \
  --scaling fill \
  --indicator-radius 105 \
  --indicator-thickness 7 \
  --inside-color 0b0f17cc \
  --inside-clear-color 00e5ff33 \
  --inside-ver-color 38bdf833 \
  --inside-wrong-color ff2a5544 \
  --ring-color 1e3a5f \
  --ring-clear-color 00e5ff \
  --ring-ver-color 38bdf8 \
  --ring-wrong-color ff2a55 \
  --key-hl-color 00e5ff \
  --bs-hl-color ff9f1c \
  --line-color 0b0f1700 \
  --separator-color 00000000 \
  --text-color e2e8f0 \
  --text-clear-color 00e5ff \
  --text-ver-color 38bdf8 \
  --text-wrong-color ff2a55 \
  --font "Ubuntu Sans Mono"
