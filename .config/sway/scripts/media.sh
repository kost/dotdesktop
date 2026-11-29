#!/usr/bin/env bash
# Volume, Mic, and Brightness controller with sleek dunst OSD progress bars.

case "$1" in
  vol-up)
    wpctl set-mute @DEFAULT_AUDIO_SINK@ 0
    wpctl set-volume -l 1.5 @DEFAULT_AUDIO_SINK@ 5%+
    vol=$(wpctl get-volume @DEFAULT_AUDIO_SINK@ | awk '{printf "%d", $2*100}')
    notify-send -h string:x-dunst-stack-tag:osd -h int:value:"$vol" -t 1500 "Volume" "${vol}%"
    ;;
  vol-down)
    wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-
    vol=$(wpctl get-volume @DEFAULT_AUDIO_SINK@ | awk '{printf "%d", $2*100}')
    notify-send -h string:x-dunst-stack-tag:osd -h int:value:"$vol" -t 1500 "Volume" "${vol}%"
    ;;
  vol-mute)
    wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle
    out=$(wpctl get-volume @DEFAULT_AUDIO_SINK@)
    if [[ "$out" == *MUTED* ]]; then
      notify-send -h string:x-dunst-stack-tag:osd -h int:value:0 -t 1500 "Volume" "Muted"
    else
      vol=$(awk '{printf "%d", $2*100}' <<< "$out")
      notify-send -h string:x-dunst-stack-tag:osd -h int:value:"$vol" -t 1500 "Volume" "${vol}%"
    fi
    ;;
  mic-mute)
    wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle
    out=$(wpctl get-volume @DEFAULT_AUDIO_SOURCE@)
    state="Live"
    [[ "$out" == *MUTED* ]] && state="Muted"
    notify-send -h string:x-dunst-stack-tag:osd -t 1500 "Microphone" "$state"
    ;;
  bright-up|bright-down)
    dev="intel_backlight"
    cur=$(cat "/sys/class/backlight/$dev/brightness" 2>/dev/null || echo 100)
    max=$(cat "/sys/class/backlight/$dev/max_brightness" 2>/dev/null || echo 400)
    step=$(( max / 20 ))
    (( step < 1 )) && step=1
    if [[ "$1" == "bright-up" ]]; then
      nxt=$(( cur + step ))
      (( nxt > max )) && nxt=$max
    else
      nxt=$(( cur - step ))
      (( nxt < 4 )) && nxt=4
    fi
    busctl call org.freedesktop.login1 /org/freedesktop/login1/session/auto \
      org.freedesktop.login1.Session SetBrightness ssu backlight "$dev" "$nxt" 2>/dev/null
    pct=$(( nxt * 100 / max ))
    notify-send -h string:x-dunst-stack-tag:osd -h int:value:"$pct" -t 1500 "Brightness" "${pct}%"
    ;;
esac
