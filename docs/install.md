# Installing Clarit

## Supported target

- Linux x86_64 (validated on Ubuntu 26.04.1 LTS, kernel 7.0.0-48-generic).
- OpenCL-capable GPU with an installed ICD (validated with Intel OpenCL ICD).
- A GTK4/libadwaita desktop session for `clarit-ui`.
- Chrome or Microsoft Edge with Manifest V3 extension support for browser
  enhancement. X11/XWayland is required for the screen-capture fallback;
  native Wayland capture/overlay is not supported.

See `hardware.md` for tested hardware and `limitations.md` for all known gaps.

## Debian package

Release artifacts are in `dist/`:

- `clarit_1.0.2-1_amd64.deb` (also hardlinked as `dist/clarit.deb`)
- `clarit-companion-1.0.2.zip`

Install with apt (recommended, resolves dependencies):

```sh
sudo apt install ./dist/clarit_1.0.2-1_amd64.deb
```

or:

```sh
sudo dpkg -i ./dist/clarit_1.0.2-1_amd64.deb
sudo apt-get install -f
```

The package installs only under `/usr`:

| Path | Contents |
|---|---|
| `/usr/bin/clarit-engine` | native engine (OpenVINO + OpenCL) |
| `/usr/bin/clarit-ui` | GTK4/libadwaita control panel |
| `/usr/bin/clarit` | launcher (starts user service, opens panel) |
| `/usr/lib/clarit/` | bundled OpenVINO runtime libraries |
| `/usr/share/clarit/models/openvino/` | shipped IR/XML model assets |
| `/usr/share/clarit/shaders/` | OpenCL kernels |
| `/usr/share/clarit/extension/` | Clarit Companion extension (unpacked) |
| `/usr/share/clarit/clarit-companion-1.0.2.zip` | companion extension archive |
| `/usr/share/clarit/CompanionSetup.html` | setup/help page |
| `/usr/share/clarit/TestSite/` | local Test Lab page |
| `/usr/share/applications/com.clarit.App.desktop` | desktop entry |
| `/usr/share/icons/hicolor/` | Clarit app icon (SVG and PNG sizes) |
| `/usr/lib/systemd/user/clarit.service` | engine user unit |
| `/usr/lib/systemd/user/clarit-ui.service` | panel user unit |
| `/usr/share/doc/clarit/` | docs, licenses, upstream notices |

The package does not modify existing user configuration, does not delete user
data, and does not automatically enable login services.

## Browser extension

Chrome or Microsoft Edge:

1. Open `chrome://extensions` or `edge://extensions`.
2. Enable **Developer mode**.
3. Choose **Load unpacked**.
4. Select `/usr/share/clarit/extension` (the package copy), or unzip
   `clarit-companion-1.0.2.zip` and select the extracted
   `clarit-companion` folder.
5. Reload any video tab.

The extension is a Clarit-branded copy of the upstream Lucid companion
extension: manifest name, description and icons are Clarit; frame protocol,
engine compatibility and drawing behaviour are unchanged. Internal protocol
identifiers (`lucid` message keys, bridge fields, etc.) are retained so the
unmodified upstream engine protocol and persisted settings continue to work.

## Launching

- Application menu: **Clarit**.
- Terminal: `clarit` (starts the user engine service if available and opens
  the panel).
- Explicit user service commands:

  ```sh
  systemctl --user daemon-reload
  systemctl --user start clarit.service
  clarit-ui
  ```

- **Launch at login** in the panel runs
  `systemctl --user enable clarit.service clarit-ui.service` (and disable in
  reverse). The macOS Login Items approval flow is not applicable.

## Configuration and state

User data is stored in the standard XDG locations and is preserved across
package upgrades and removals:

- `$XDG_CONFIG_HOME/lucid/settings.json` (default `~/.config/lucid/`) —
  persisted `strength`, `enabled`, `latencySeconds`, matching upstream keys.
- `$XDG_STATE_HOME/lucid/` (default `~/.local/state/lucid/`) — bridge token
  and device calibration cache.

Internal compatibility names (`org.lucid.Engine`, `/org/lucid/Engine`,
`LUCID_*` environment variables, XDG directory `lucid`, and upstream model
names `lucidnano_*`) are intentionally retained for protocol and data
compatibility. All user-facing branding is **Clarit** (`clarit-engine`,
`clarit-ui`, `com.clarit.App`, `clarit.service`, `clarit-ui.service`).

## Verification commands

```sh
clarit-engine --version        # clarit-engine 1.0.2 (Linux)
clarit-ui --version            # clarit-ui 1.0.2 (Linux)
gdbus call --session --dest org.lucid.Engine \
  --object-path /org/lucid/Engine --method org.lucid.Engine.GetStatus
```

## Install validation status

The final release package was validated by `dpkg-deb --info`/`--contents`,
extracting to a temporary root and executing the packaged engine/UI paths,
and a fake-root `dpkg` install/remove cycle. A real-system
`pkexec apt-get` install/removal cycle succeeded for an earlier 1.0.2-1 build
on the validated machine and preserved user state, but the final rebuilt
artifact could not be re-installed in the release session because interactive
polkit password authentication failed (`pam_unix`: auth could not identify
password). Run the `sudo apt install` command above on the target system (see
`docs/release-checklist.md` and `docs/final-release-report.md`).
