# Using ImPulse

Open an image or a directory from your file manager, drop it into the window,
or pass its path on the command line:

```bash
impulse /path/to/photo.jpg
impulse /path/to/photos
impulse --help
```

## Browse and inspect

In image view, use Page Down or J for the next image, Page Up or K for the
previous one. These work at any zoom. Left/Right also switch images when
fitting the window or width, and pan at original size or free zoom. The mouse
wheel also browses unless the image consumes the scroll.

Enter or Backspace opens the folder view. Use the arrow keys to select a
thumbnail, Enter to open it, and Backspace to go to the parent folder. Ctrl+A
selects all entries. The directory tree provides another way to navigate.

Use `1` to fit the image to the window, `2` to fit its width and `3` for original
size. Ctrl+wheel zooms at the cursor. F or F11 toggles fullscreen; Esc leaves
fullscreen or quits when windowed. A surfaced dialog or overlay handles Esc
first.

At original size, switching images preserves the relative position on the
image. Free zoom normally resets on the next image. **Lock zoom** keeps the
chosen scale across images; **Lock zoom and position** also keeps the same
region in view. Search for **Lock zoom** in **Preferences → Controls** to
bind either action. For example,
zoom in, lock zoom and position, then use the arrows to pan and J/K to
compare the same detail across photos.

## Edit and save

Use X for crop, R for resize, Ctrl+R/Ctrl+L for rotation, and H/V for horizontal
or vertical flip. These operations apply to editable still images. Unsaved edits
are kept as drafts; browsing away does not write over the source image.

Press X and drag on the canvas to select a crop. Tab moves to the width field.
Esc cancels just the selection and closes Crop, including from a number field.
On the canvas, X also cancels. Enter or **Crop** applies a valid selection in
memory and closes Crop. Review the result before saving.

Ctrl+Z undoes one applied edit at a time. In **Unsaved edits**, Ctrl+S saves,
Ctrl+Shift+S opens **Save As**, and Esc discards all unsaved changes. These
shortcuts are fixed while the prompt is active. Enter leaves the prompt open.
Finish or cancel Crop or Resize to return to the prompt. Cancelling Save As
keeps the draft available to undo. A successful save clears the undo history.

If the app closes unexpectedly, look for the last draft PNG in the
`edit-drafts` folder under ImPulse's local application data directory.
Copy it to a separate location before editing it.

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

## External commands

Open **Preferences → Controls** and click **Add → External command**. Enter a name such as “Edit in GIMP” and a command
such as `gimp %file%`. Assign a shortcut if you want one, then click **OK** and
**Apply**. The command appears directly in the image context menu.

Use double quotes around program paths or arguments containing spaces. ImPulse
passes `%file%` as the path of the file on disk, without unsaved edits. It starts
the program directly, so use an executable script for shell pipelines.

Use **Edit** to change the name or command. **Remove** lets you unbind a key
or delete the command across all views. Resetting shortcuts keeps the commands.

## Default keyboard reference

Press P to open **Preferences → Controls**. Find an action by category, name
or shortcut. Each action has one row with all its keys and mouse gestures.
For example, **Context menu** lists both Menu and RMB (right click). Use
**Add** for another shortcut, or **Edit** / **Remove** to change just one.
Search includes all actions. To browse actions without a default or custom
shortcut, choose **Show more unassigned actions** at the end of the list.
They appear in their usual categories. External commands always appear,
even without shortcuts. Hover over a shortcut to see the defaults. Apply or
accept to save changes, including **Reset to defaults**.

ImPulse chooses where each shortcut works. For example, assigning F to Crop
makes F crop while viewing an image and keeps F for fullscreen in the folder
view. Remove that Crop binding to restore fullscreen in both views.
A shortcut assigned to another action in the same context replaces it.
The folder grid handles its own mouse gestures, including double-click to
open and Ctrl+wheel for thumbnail size. A double-click on the image also
sends the first click, so consider a modifier when assigning both gestures.

Esc and Enter have fixed roles. In the folder grid, the arrow keys, Home,
End, PgUp and PgDown always move the selection. You can assign additional
shortcuts for switching views and customize Select All, sorting, paste and
parent-folder shortcuts in the folder view. Return and keypad Enter share
one binding, including combinations such as Ctrl+Enter.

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
| Document, any zoom | PgUp / PgDown or K / J | Previous / next image |
| Fit window or width | Left / Right | Previous / next image |
| Document | Shift+Left / Shift+Right | Previous / next folder |
| Document | Home / End | First / last image |
| Document | Enter / Backspace | Open folder view |
| Document | 1 / 2 / 3 | Fit window / fit width / original size |
| Still image | Space | Toggle fit window / original size |
| Image or animation | Shift+Space | Cycle fit modes |
| Image or animation | Up / Down | Scroll vertically |
| Animation or video | Space | Pause / resume |
| Video | Up / Down | Raise / lower volume |
| Document | Ctrl+wheel, + / − | Zoom |
| Document | I / F5 | Image information / reload |
| Document | X / R | Crop / resize |
| Document | Ctrl+R / Ctrl+L | Rotate right / left |
| Document | H / V | Flip horizontally / vertically |
| Unsaved edits | Ctrl+S / Ctrl+Shift+S | Save / Save As |
| Document | Ctrl+Z | Undo the last edit |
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
| Original size or free zoom | Left / Right | Pan horizontally |

Rebinding Space or Up/Down in the image view changes both uses of that
key. Folder navigation has separate bindings.

The tables in `src/model/components/actionmanager/actions_table.cpp` define the defaults. Upstream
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
