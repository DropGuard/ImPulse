# ImPulse

A Qt6 image viewer for Linux and Windows, modernizing
[qimgv](https://github.com/easymodo/qimgv) with a Rust directory engine,
asynchronous image loading and step-by-step undo.
GPL-3.0 · v0.1.0

![ImPulse document view](docs/images/document.png)

## Browse, inspect and edit

- Browse images with the keyboard, thumbnail strip or folder grid; use the
  directory tree to move between folders.
- Fit, zoom, crop, resize, rotate and flip still images. Edits remain drafts
  until you save or discard them. Ctrl+Z undoes one edit at a time.
- View animations and, with the optional mpv player, videos. Available image
  formats depend on the plugins included in your installation.
- Customize keyboard and mouse shortcuts by action and [run external commands](docs/USAGE.md#external-commands).

Open a file or folder, then use Left/Right to browse. At original size or free
zoom the arrows pan; use PgUp/PgDown or K/J to switch images at any zoom.
Enter opens the folder view; Enter on a selected thumbnail returns to the image.
F11 toggles fullscreen, P opens Preferences, and Ctrl+S saves from **Unsaved edits**. See the
[usage guide and keyboard reference](docs/USAGE.md) for editing, drafts,
file operations and format details.

![ImPulse folder view](docs/images/folder.png)

## Install

Download the package for your platform from the
[releases page](https://github.com/DropGuard/ImPulse/releases). Availability
depends on the release; a development build or CI artifact is not a published
release.

### Linux

Download the `.AppImage`, make it executable in your file manager (or with
`chmod +x ImPulse-*.AppImage`), then run it. The package includes Qt, codecs
and the engine. If your distribution does not provide the required FUSE
runtime, you can extract and run the AppImage:

```bash
./ImPulse-<version>-x86_64.AppImage --appimage-extract
./squashfs-root/AppRun /path/to/image.jpg
```

Use the actual filename you downloaded. The AppImage is built against an
Ubuntu 22.04 baseline; desktop compatibility still needs verification on your
system. Distribution packages named `qimgv` install upstream qimgv.

To install or update from a source checkout, [set up the Linux toolchain](DEVELOPING.md#linux)
once, then run `./install_linux.sh`. It builds as your user and uses `sudo` to
install under `/usr/local`. Restart ImPulse after updating.

### Windows

Download `ImPulse-<version>-windows-x86_64-setup.exe` and run the installer.
It installs for the current user under `%LOCALAPPDATA%\Programs\ImPulse`,
without administrator rights or automatic file associations. Launch ImPulse
from the installed shortcut and open or drop in an image.

Close ImPulse before upgrading. Uninstall through Windows Settings. Upgrade
and uninstall preserve `bin\conf` and `bin\cache`, including retained drafts;
remove those directories yourself only when you no longer need their contents.

For source builds on either platform, see [DEVELOPING.md](DEVELOPING.md).

## Changes from qimgv

The Rust engine owns directory membership and ordering. Qt consumes versioned
snapshots and binds selection to stable row IDs. Paired rename notifications
preserve row identity, helping keep selection and thumbnails attached to the
same entry. Snapshot and asynchronous delivery tests exercise these contracts;
they do not imply immunity to all concurrency or filesystem failures.

Keyboard bindings are scoped to the active document, inspection or folder
view. The keymap has changed and ImPulse does not import qimgv configuration.
The folder bookmarks strip was removed; the directory tree remains available.
The interface and artwork originate from upstream.

[Performance methodology and measured baseline](docs/PERFORMANCE.md) describe
what is measured, the test environment and current limitations. Measurements
are specific to that environment; no speedup over upstream is claimed.

## Development and release validation

Architecture contracts, toolchain setup, tests, analysis, sanitizers and
packaging are in [DEVELOPING.md](DEVELOPING.md). The
[desktop acceptance checklist](docs/DESKTOP_ACCEPTANCE.md) records the manual
checks needed alongside automated tests before publishing a release.

## License

GPL-3.0, as upstream. ImPulse is a fork of
[qimgv](https://github.com/easymodo/qimgv) by easymodo and contributors.
See [LICENSE](LICENSE).
