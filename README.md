# QUICK START

Install all runtime, font, panel, and Wayland HUD build packages in one command:

```bash
sudo apt-get update && sudo apt-get install -y git stow sway swaybg swayidle swaylock waybar wl-mirror wmenu kitty foot dunst diodon libnotify-bin wireplumber pulseaudio-utils pavucontrol network-manager network-manager-gnome power-profiles-daemon htop iproute2 python3 python3-cairo fonts-font-awesome fonts-ubuntu build-essential pkg-config libwayland-dev libwayland-bin wayland-protocols libcairo2-dev libpango1.0-dev gnome-calendar conky-all
git clone https://github.com/kost/dotdesktop
cd dotdesktop
stow -t "$HOME" .
make -C ~/.config/sway/hud
/usr/bin/python3 ~/.config/sway/scripts/generate_wallpaper.py
```

# COMMON ACTIONS

```
stow -D -t "$HOME" . # cleanly removes the symlinks without deleting your repo files
stow -n -v -t "$HOME" .  # dry-run preview showing what it would link before touching anything.
```

# NOTES

> **Note:** `gnome-calendar` (clock left-click) and `conky-all` (standalone `~/.config/conky/cyberpunk.conf`) are optional. Your user should also be in the `adm` or `systemd-journal` group for full live log tailing without `sudo`.


