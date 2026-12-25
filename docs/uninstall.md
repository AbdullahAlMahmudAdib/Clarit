# Uninstalling Clarit

Removing Clarit does not delete your settings, calibration cache, browser
profile, or any other user data.

## 1. Stop user services (optional)

If the panel's **Launch at login** option was enabled, disable the units
first so user enable symlinks are cleaned up:

```sh
systemctl --user disable --now clarit-ui.service clarit.service
systemctl --user daemon-reload
```

## 2. Remove the Debian package

```sh
sudo apt remove clarit
```

or remove configuration/package metadata as well:

```sh
sudo apt purge clarit
```

This removes files installed under `/usr` (binaries, bundled OpenVINO
libraries, models, shaders, extension copy, desktop entry, icons, systemd user
units, and package documentation). Neither `remove` nor `purge` runs a script
that deletes files under your home directory; user data is left in place by
design.

## 3. Remove the browser extension

In Chrome or Edge:

1. Open `chrome://extensions` or `edge://extensions`.
2. Find **Clarit Companion** and choose **Remove**.

## 4. User data kept on disk

Delete these manually only if you no longer want the settings or cached
calibration:

- `~/.config/lucid/` — `settings.json` (`strength`, `enabled`,
  `latencySeconds`).
- `~/.local/state/lucid/` — bridge token and `device-calibration.json`.

If `XDG_CONFIG_HOME` or `XDG_STATE_HOME` is set, the files are under
`$XDG_CONFIG_HOME/lucid` and `$XDG_STATE_HOME/lucid` instead.

## 5. Verify removal

```sh
dpkg -l clarit                       # should not be installed
command -v clarit-engine clarit-ui   # should print nothing
test ! -e /usr/share/clarit && echo "system files removed"
```

The browser extension directory and user data paths above are the only
remaining pieces; user data is intentionally preserved.
