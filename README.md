# QUICK START

```
sudo apt-get install git stow
git clone ...
cd dotdesktop/.config
stow -t $HOME sway kitty foot dunst conky
```

# COMMON ACTIONS

```
stow -D sway # cleanly removes the symlinks without deleting your repo files
stow -n -v sway # dry-run preview showing what it would link before touching anything.
```


