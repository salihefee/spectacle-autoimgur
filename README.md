# spectacle-autoimgur

[![Build and test](https://github.com/salihefee/spectacle-autoimgur/actions/workflows/cmake-single-platform.yml/badge.svg)](https://github.com/salihefee/spectacle-autoimgur/actions/workflows/cmake-single-platform.yml)

Watch a Linux directory, upload new PNG and JPEG screenshots anonymously to Imgur, and copy the direct image URL to the Wayland clipboard.

**Use a dedicated screenshot directory.** Any application can trigger an upload by saving or moving a matching file there. The watcher cannot tell which files came from Spectacle. Anyone with the URL can view the image. The program sends the original bytes, including embedded metadata, and keeps no deletion token or URL history.

After both upload and copy succeed, the watcher sends a desktop notification with a screenshot thumbnail over D-Bus. The desktop may retain the preview in notification history. The filename and URL are omitted. Uploads and copying still work if notifications are unavailable.

## Build and test

You need a C11 compiler, CMake 3.16+, pkg-config, libcurl 7.56+, cJSON 1.7.12+, GdkPixbuf, and GLib/GIO. The tests use Python 3.9+ with PyGObject, dbus-python, and dbus-run-session. At runtime, install wl-clipboard and GNU coreutils for `wl-copy` and `timeout`.

On Debian or Ubuntu, install the dependencies with

```sh
sudo apt install build-essential cmake pkg-config libcurl4-openssl-dev libcjson-dev libgdk-pixbuf-2.0-dev libglib2.0-dev wl-clipboard coreutils \
    python3 python3-dbus python3-gi gir1.2-gdkpixbuf-2.0 dbus-daemon
```

Build, test, and optionally install into your home directory.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
(cd build && ctest --output-on-failure)
cmake --install build --prefix "$HOME/.local"
```

The integration tests use a loopback HTTP server, temporary directories, a stub for `wl-copy`, and a notification service on a private D-Bus session. They require no Imgur account or desktop session. Pass `-DBUILD_TESTING=OFF` at configure time to build without Python.

## Run

Set Spectacle's save directory to an existing directory that you want to share. The default is `$HOME/Pictures/Screenshots`. Use an Imgur application client ID.

```sh
export IMGUR_CLIENT_ID='your-client-id'
./build/spectacle_autoimgur
# Or specify a directory
./build/spectacle_autoimgur -d "$HOME/Pictures/Share"
```

The original `spectacle_autoimgur [DIRECTORY] CLIENT_ID` form still works. Command-line arguments can appear in process listings. The watcher omits client IDs and image links from its logs.

## Run in a Wayland session with systemd

The [example user service](systemd/spectacle-autoimgur.service) starts with the graphical session. If the user manager has yet to receive `WAYLAND_DISPLAY` or the Wayland socket is missing, systemd retries every 10 seconds until the display is ready or the session ends. It expects the binary under `~/.local/bin`. After installing the binary, run these commands from the repository root.

```sh
install -Dm644 systemd/spectacle-autoimgur.service ~/.config/systemd/user/spectacle-autoimgur.service
if [ ! -e ~/.config/spectacle-autoimgur.env ]; then
    install -m600 systemd/spectacle-autoimgur.env.example ~/.config/spectacle-autoimgur.env
fi
systemctl --user daemon-reload
```

Edit `~/.config/spectacle-autoimgur.env` and fill in `IMGUR_CLIENT_ID`. By default the service uploads new images from `~/Pictures/Screenshots`. To watch another directory, set `SCREENSHOT_DIR` to its absolute path in the same file. Confirm the directory exists and that you want to share new images there before starting.

```sh
systemctl --user enable --now spectacle-autoimgur.service
systemctl --user status spectacle-autoimgur.service
journalctl --user -u spectacle-autoimgur.service -f
```

After changing the environment file or updating the binary, run `systemctl --user restart spectacle-autoimgur.service`. To stop uploads and disable autostart, run `systemctl --user disable --now spectacle-autoimgur.service`.

If copying fails, check that `wl-copy` works in a terminal and that `systemctl --user show-environment` includes the session's `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR`. Uploads can still succeed when the clipboard is unavailable.

## Diagnosing slow uploads

Run `journalctl --user -u spectacle-autoimgur.service -f` while taking screenshots. Each transfer logs the image size, total request time, connection setup time, and number of new connections. The watcher reuses open connections when possible. Clipboard time is logged separately.

With libcurl 8.10 or later, `send` measures time from setup until libcurl sends the last request byte. `response` measures the remaining time until the request finishes, including network transit and Imgur processing. Neither measures the VPN in isolation. Compare similar-sized images across networks. A screenshot waiting behind another upload can take longer than its own logged request time.

## Behavior and limits

- The watcher monitors a single directory. It skips existing files at startup, subdirectories, hidden names, symlinks, and non-regular files. Extensions are case-insensitive.
- PNG uploads can start while GNOME still has the file open. The watcher checks the signature, chunk boundaries, image data and final `IEND` chunk on writes, close and move-in. It skips incomplete PNGs. JPEGs still require a close or move-in and a matching signature. These checks do not fully decode the image.
- The running watcher remembers the last attempted version of each file by device, inode, size and modification time. A delayed close or rename of that version cannot cause a second request, even after a failed upload. This in-memory record resets on restart. A separate copy of an image counts as a new file.
- Use unique filenames. An overwrite can trigger another upload. Events refer to filenames, so a file replaced or deleted before processing can change what gets uploaded or cause a missed upload. Move completed files into the directory after closing them.
- Uploads run one at a time in event order. The inotify queue stays active during uploads. If it overflows, the watcher warns and continues without scanning old screenshots. Moving or removing the watched directory causes a failure exit so a supervisor can restart it.
- Uploads time out after 10 seconds. The clipboard helper has a five-second timeout. Failed operations are logged and skipped. Retrying a timed-out upload could create a duplicate, so there are no automatic retries.
