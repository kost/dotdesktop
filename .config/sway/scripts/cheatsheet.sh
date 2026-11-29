#!/usr/bin/env bash
# Interactive Cyberpunk Sway Cheatsheet ($mod+F1)
cat << 'EOF'
╔══════════════════════════════════════════════════════════════╗
║              CYBERPUNK SWAY // KEYBINDINGS                  ║
╠══════════════════════════════════════════════════════════════╣
║  CORE                                                        ║
║   Mod + Return          Launch kitty terminal                ║
║   Mod + Shift + Return  Launch translucent foot terminal     ║
║   Mod + d               App launcher (wmenu)                 ║
║   Mod + ` (grave)       Toggle dropdown kitty Ops scratchpad ║
║   Mod + q               Kill focused window                  ║
║   Mod + Shift + q       Exit Sway immediately (no confirm)   ║
║   Mod + Shift + c       Reload Sway config                   ║
║   Mod + Shift + p       Power menu [l]ock [s]uspend [r]eboot ║
║   Mod + l               Lock screen immediately (5m auto)    ║
║   Mod + k               Cycle display (Right/Left/Mirror)    ║
║   Mod + j               Toggle Privacy Mode (HUD off + Pres) ║
║                                                              ║
║  BACKGROUND HUD & PANEL                                      ║
║   Mod + Shift + t       Toggle Conky HUD & Log Tail on/off   ║
║   Mod + Shift + g       Cycle log filter (ALL / SEC / ERR)   ║
║   Mod + Shift + b       Cycle bar (Full/Norm/Brief/Pres/Min) ║
║                                                              ║
║  WINDOWS & LAYOUT                                            ║
║   Mod + Arrows          Move focus                           ║
║   Mod + Shift + h/j/k/l Move window                          ║
║   Mod + b / v           Split horizontal / vertical          ║
║   Mod + s / w / e       Stacking / Tabbed / Toggle split     ║
║   Mod + f               Fullscreen                           ║
║   Mod + Shift + Space   Toggle floating                      ║
║   Mod + r               Resize mode                          ║
║   Mod + 1..0            Switch workspace (Shift to move)     ║
║   Mod + [ / ]           Cycle prev/next workspace            ║
║   Mod + Shift + - / -   Send to / show scratchpad            ║
║                                                              ║
║  BOTTOM PANEL CLICK ACTIONS                                  ║
║   Click Net             nm-connection-editor (Right: ports)  ║
║   Click CPU / RAM       Open htop                            ║
║   Click Audio           Mute (Right: pavucontrol, Scroll ±)  ║
║   Click Battery         Cycle power profile (Right: details) ║
║   Click HUD             Toggle HUD (Right: cycle log mode)   ║
║   Click Clock           Calendar (Right: cycle bar mode)     ║
╚══════════════════════════════════════════════════════════════╝
EOF
read -n 1 -s -r -p "  Press any key to close..."
