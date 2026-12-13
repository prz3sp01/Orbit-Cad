# Orbit-Cad
A background daemon written in pure C using `libevdev` and `uinput` for Linux. Designed to turn a trackball (built around the **Kensington Orbit** / Eagle Trackball and compatible with other `evdev` trackballs) into a 3D CAD navigation controller for tools like **FreeCAD** and **ForemkaCAD**, paired with a standard mouse.

<img width="2040" height="1530" alt="20261213_162751" src="https://github.com/user-attachments/assets/cc9469c3-0eb8-48f5-bb98-bfbb4d01339f" />

## 🚀 Key Features
- **3D Orbit on Ball Movement:** Moving the trackball without holding buttons emulates holding `BTN_LEFT` for smooth 3D view rotation.
- **Two-Stage Orbit Timer:** Pairs `idle_release_ms` with a configurable `slow_window_ms` hold window so slow or intermittent ball movement does not chop or drop orbit mid-turn.
- **Pan & ESC Mapping:** Holding `BTN_LEFT` while moving the ball maps to `BTN_RIGHT` (panning), while `BTN_RIGHT` maps to `KEY_ESC`.
- **Scroll Wheel / Ring Passthrough:** Forwards `REL_WHEEL` and `REL_WHEEL_HI_RES` zoom events directly.
- **Optional Cursor Return & Centering:** Supports stepping back by accumulated `(-dx, -dy)` or clamping to the top-left corner and stepping to `(center_x, center_y)`.
- **On-the-Fly Mode Toggle (`cad_mode`):** Press one button and the second within `combo_window_ms` to toggle `cad_mode` (`1` ↔ `0`) without restarting the daemon.
- **USB Hotplug & Config Reload:** Automatically reopens the input device after USB unplug/replug and reloads `~/.config/orbit_cad.conf` on `SIGHUP`.
- **Built-in User Service Installer:** Includes `--install` and `--uninstall` to install the binary to `~/.local/bin/orbit_cad`, generate a default config if missing, and manage the `systemd --user` service.

## 🛠️ Hardware & System Requirements
To run properly on Ubuntu / Debian Linux, ensure your system meets the following requirements:
- **Input Subsystem:** Linux `evdev` and `uinput` support (compatible with Kensington Orbit and other trackballs/mice exposing `REL_X`, `REL_Y`, `REL_WHEEL`, `BTN_LEFT`, `BTN_RIGHT`).
- **Build Dependencies:** `gcc`, `pkg-config`, and `libevdev-dev` (`sudo apt install -y build-essential pkg-config libevdev-dev`).
- **User Permissions:** Read access to `/dev/input/event*` via the `input` group (`sudo usermod -aG input "$USER"`, followed by a full session re-login).

## ⚙️ Configuration (`~/.config/orbit_cad.conf`)
Lines starting with `#` and blank lines are ignored. Reload changes live with `systemctl --user reload orbit-cad.service` or `pkill -HUP orbit_cad`.

- `device`: Path to the `evdev` input node (default: `/dev/input/by-id/usb-047d_Kensington_Eagle_Trackball_Mouse-event-mouse`).
- `idle_release_ms`: Initial idle time in ms before entering the slow-motion window or releasing orbit (default: `250`).
- `slow_window_ms`: Grace window in ms after the last ball movement to keep orbit active during slow motion (default: `700`).
- `return_cursor`: `1` steps the cursor back by `(-dx, -dy)` after orbit/pan; `0` disables delta return (default: `0`).
- `return_to_center`: `1` clamps to top-left and steps to `(center_x, center_y)` after orbit/pan; `0` disables centering (default: `1`).
- `center_x`: Target X step offset from top-left when `return_to_center = 1` (default: `960`).
- `center_y`: Target Y step offset from top-left when `return_to_center = 1` (default: `540`).
- `move_threshold`: Minimum absolute `REL_X` / `REL_Y` movement required to initiate orbit from rest (default: `1`).
- `cad_mode`: Initial CAD mode on startup: `1` (CAD active) or `0` (standard pass-through) (default: `1`).
- `combo_window_ms`: Maximum time window in ms between pressing both buttons to toggle `cad_mode` (default: `250`).

## 🎮 Compilation & Installation Instructions
Compile from source:
```bash
gcc -O2 -Wall -Wextra orbit_cad.c -o orbit_cad $(pkg-config --cflags --libs libevdev)
Install binary (~/.local/bin/orbit_cad), default config (~/.config/orbit_cad.conf), and systemd --user service (~/.config/systemd/user/orbit-cad.service):

./orbit_cad --install
```
Service management and uninstall:
```bash
systemctl --user status orbit-cad.service
systemctl --user start orbit-cad.service
systemctl --user stop orbit-cad.service
systemctl --user reload orbit-cad.service
~/.local/bin/orbit_cad --uninstall
```
## 📄 License & Credits

- **License:** [MIT License](LICENSE)
- **Copyright:** (c) 2026 Karol "prz3sp01" Przespolewski
- **Contact:** karol@przespol.eu
