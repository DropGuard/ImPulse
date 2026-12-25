# Using ImPulse

Open an image or a directory from your file manager, drop it into the window,
or pass its path on the command line:

```bash
impulse /path/to/photo.jpg
impulse /path/to/photos
impulse --help
```

## Browse and inspect

In document view, use Left/Right or the mouse wheel to browse images. Enter or
Backspace opens the folder view. In folder view, use the arrow keys to select a
thumbnail, Enter to open it, and Backspace to go to the parent folder. Ctrl+A
selects all entries. The directory tree provides another way to navigate.

Use `1` to fit the image to the window, `2` to fit its width and `3` for original
size. Ctrl+wheel zooms at the cursor. F or F11 toggles fullscreen; Esc leaves
fullscreen or quits when windowed. A surfaced dialog or overlay handles Esc
first. When inspecting a zoomed image, Left/Right can pan instead of navigating.

## Edit and save

Use X for crop, R for resize, Ctrl+R/Ctrl+L for rotation, and H/V for horizontal
or vertical flip. These operations apply to editable still images. Unsaved edits
are kept as drafts; browsing away does not write over the source image.

Ctrl+S explicitly saves, and Ctrl+Shift+S opens Save As. Ctrl+Z **discards the
current edits**; it is not a step-by-step undo command. Ctrl+Alt+R opens recovery
for retained drafts. Keep application cache/draft data if you need those drafts.

If another program changes the source, ImPulse checks the observed content
before replacing it and reports a conflict. The check cannot prevent another
writer changing the file in the interval immediately before commit. Use Save As
to keep a separate result when working on the same file in multiple programs.

Del moves the current image or selected entries to trash. Shift+Del deletes
permanently. F2 renames. Ctrl+C copies file references; Ctrl+Shift+C copies paths.
In document view, Ctrl+V pastes an image; in folder view it pastes files into the
current directory. C/M open copy-to-folder/move-to-folder controls.

In image view, press L to copy the current file straight to the system Pictures
folder. If a file with the same name exists, ImPulse skips it. Choose a different
**Quick copy folder** in **Preferences → Advanced**, or clear the field to use
the system folder again.

## Default keyboard reference

These are the shipped defaults. Press P to open Preferences and edit shortcuts;
your configuration may differ. Bindings are scoped to the active view, so the
same key can serve different purposes in document and folder views.

| Context | Keys | Action |
| --- | --- | --- |
| Global | Ctrl+O | Open a file |
| Global | P | Preferences and shortcut editor |
| Global | F / F11 | Toggle fullscreen |
| Global | Esc / Ctrl+Q | Leave fullscreen or quit / quit |
| Global | F2 | Rename |
| Global | Del / Shift+Del | Trash / permanently delete |
| Global | Ctrl+C / Ctrl+Shift+C | Copy file references / copy paths |
| Global | Ctrl+D | Show in file manager |
| Global | Ctrl+Alt+R | Recover drafts |
| Document | Left / Right, PgUp / PgDown | Previous / next image |
| Document | Shift+Left / Shift+Right | Previous / next folder |
| Document | Home / End | First / last image |
| Document | Enter / Backspace | Open folder view |
| Document | 1 / 2 / 3 | Fit window / fit width / original size |
| Document | Space / Shift+Space | Toggle / cycle fit mode |
| Document | Ctrl+wheel, + / − | Zoom |
| Document | I / F5 | Image information / reload |
| Document | X / R | Crop / resize |
| Document | Ctrl+R / Ctrl+L | Rotate right / left |
| Document | H / V | Flip horizontally / vertically |
| Document | Ctrl+S / Ctrl+Shift+S | Save / Save As |
| Document | Ctrl+Z | Discard current edits |
| Document | Ctrl+P | Print |
| Document | Ctrl+V | Paste image |
| Document | C / M | Copy / move to folder |
| Document | L | Quick copy (defaults to Pictures) |
| Document | Backtick / Ctrl+backtick | Slideshow / shuffle |
| Video | Ctrl+Right / Ctrl+Left | Seek forward / backward |
| Video | . / , | Step forward / backward a frame |
| Folder | Arrow keys, PgUp / PgDown | Move selection |
| Folder | Home / End | First / last entry |
| Folder | Enter / Backspace | Open selection / parent folder |
| Folder | Ctrl+A / Ctrl+V | Select all / paste files here |
| Inspect | Left / Right | Pan horizontally |

The declarations in `src/model/actions_table.h` define the defaults. Upstream
qimgv shortcut configurations are not imported.

## Formats and playback

Image support depends on the Qt image plugins shipped in your installation.
JPEG, PNG, GIF, BMP, WebP, TIFF and SVG are typical; AVIF, HEIF/HEIC and JPEG XL
require the corresponding deployed plugin. Animation support also depends on
format and plugin capabilities. A filename extension alone does not guarantee
a file will decode. Video playback uses the optional libmpv player plugin;
video thumbnail extraction also needs the packaged standalone mpv executable.

For troubleshooting, include your OS, ImPulse version, installation source and
`impulse --build-options` output, plus the steps to reproduce. That command
lists compiled features, not every deployed image format. Session logs are
kept under the application's cache `logs/` directory. Review logs for personal
file paths before sharing them.
