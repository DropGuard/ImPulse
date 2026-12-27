# ImPulse

A Qt6 image viewer for Linux and Windows, modernizing
[qimgv](https://github.com/easymodo/qimgv) with a Rust directory engine,
asynchronous image loading and step-by-step undo.

![ImPulse document view](docs/images/document.png)

## Browse, inspect and edit

- Browse images with the keyboard, thumbnail strip or folder grid. Use the
  directory tree to move between folders.
- Zoom, crop, resize, rotate and flip still images. Unsaved edits stay in memory.
- View animations and play videos with the optional mpv player. Format support
  depends on the installed plugins.
- Customize keyboard and mouse shortcuts and [run external commands](docs/USAGE.md#external-commands).

Open a photo directly, or open a folder, select a thumbnail and press Enter.
Use PgUp/PgDown to browse at any zoom. Enter returns to the folder grid. See the
[usage guide](docs/USAGE.md) for shortcuts, editing and file operations.

![ImPulse folder view](docs/images/folder.png)

## Install

Check the [releases page](https://github.com/DropGuard/ImPulse/releases) for
published packages for your platform. CI artifacts may include unreleased builds.

### Linux

Download the `.AppImage`, make it executable in your file manager (or with
`chmod +x ImPulse-*.AppImage`), then run it. If FUSE is unavailable, extract
and run the package using the downloaded filename.

```bash
./ImPulse-*-x86_64.AppImage --appimage-extract
./squashfs-root/AppRun /path/to/image.jpg
```

The AppImage targets an Ubuntu 22.04 baseline. Distribution packages named
`qimgv` install upstream qimgv.

To install or update from a source checkout, [set up the Linux toolchain](DEVELOPING.md#linux)
once, then run `./install_linux.sh`. It builds as your user and uses `sudo` to
install under `/usr/local`. Restart ImPulse after updating.

### Windows

Download `ImPulse-<version>-windows-x86_64-setup.exe` and run the installer.
It installs for the current user under `%LOCALAPPDATA%\Programs\ImPulse`,
without administrator rights or automatic file associations. Launch ImPulse
from the installed shortcut and open or drop in an image.

Close ImPulse before upgrading. Uninstall through Windows Settings. Upgrade
and uninstall preserve `bin\conf` and `bin\cache`.

For source builds on either platform, see [DEVELOPING.md](DEVELOPING.md).

## Changes from qimgv

The Rust directory engine helps keep selection and thumbnails with a renamed
file when the system reports a paired rename. ImPulse keeps the directory
tree and removes the bookmarks strip. The interface and artwork come from upstream.

Shortcuts depend on the active view and zoom mode. ImPulse uses a new keymap
and does not import qimgv settings.

## Development and release validation

[DEVELOPING.md](DEVELOPING.md) covers builds, architecture, tests and packaging.
See the [desktop acceptance checklist](docs/DESKTOP_ACCEPTANCE.md) for manual
release checks and [performance measurements](docs/PERFORMANCE.md) for the
benchmark method and results. We have no speed comparison with upstream.

## License

GPL-3.0, as upstream. ImPulse is a fork of
[qimgv](https://github.com/easymodo/qimgv) by easymodo and contributors.
See [LICENSE](LICENSE).
