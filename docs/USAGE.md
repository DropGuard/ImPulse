# Using ImPulse

Open a file or folder from your file manager, drop it into the window or pass
its path on the command line.

```bash
impulse /path/to/photo.jpg
impulse /path/to/photos
impulse --help
```

## Browse and inspect

In image view, use PgDown or J for the next image and PgUp or K for the
previous one at any zoom. Left/Right switch images when fitting the window
or width. At original size or free zoom they pan. The wheel browses unless
the image consumes the scroll.

Press F5 to reread the current file from disk, including after a failed load.
If you have unsaved edits, F5 keeps them. Discard them first to see the disk version.

Enter or Backspace opens the folder grid. Use the arrows to select a thumbnail,
Enter to open it, Backspace to go up a folder and Ctrl+A to select all. You can
also navigate with the directory tree.

Press 1 to fit the window, 2 to fit the width or 3 for original size. Ctrl+wheel
zooms at the cursor. F or F11 toggles fullscreen. Esc goes to the active dialog
or overlay first. Otherwise it leaves fullscreen or quits when windowed.

At original size, switching images preserves the relative position. Free zoom
normally resets. To compare a detail across photos, bind **Lock zoom** to keep
the scale or **Lock zoom and position** to keep the same region in view. Find
both under **Preferences → Controls**.

## Edit and save

Stop any slideshow before editing a still image. Use X to crop, R to resize,
Ctrl+R/Ctrl+L to rotate or H/V to flip. In Crop, drag a selection and press
Enter to apply it, Tab to edit the width or Esc to cancel the selection.

Edits use the full resolution of the image you started with. They stay in
memory and are lost on a crash or power failure. While the current image has
pending or unsaved edits, you cannot browse away, switch to the grid or open
another image. Closing the window brings you back to your unsaved edits.

Finish or cancel Crop or Resize to return to the **Unsaved edits** panel.
Ctrl+S saves, Ctrl+Shift+S opens **Save As**, and **Esc discards all edits**.
Cancelling **Save As** keeps your edits. Saving clears the undo history.
Ctrl+Z undoes one edit. If you reach the history limit, save or discard the
remaining changes before leaving.

If ImPulse detects a change to the original on disk, it refuses to overwrite
it. Use **Save As** to choose an unused PNG filename. Avoid writing to the
same file from two programs at once.

If the original disappears, a separate dialog offers **Save** to a new PNG,
**Discard** or **Cancel**. Cancel keeps the edits in memory and ImPulse asks
again when you quit.

## File operations

Del moves the current image or selected entries to trash. Shift+Del asks before
deleting permanently. F2 renames. In image view, C and M open the copy and
move controls.

Ctrl+C and Ctrl+Shift+C act on the current item even with multiple selections.
Ctrl+C copies a file link and, when available, image pixels. For unsaved edits
the link points to a temporary PNG. Ctrl+Shift+C copies the original path.

In image view, Ctrl+V tries to open the first clipboard URL if it is local.
If no file opens and pixels are available, ImPulse asks where to save the image
before opening it. In the grid, Ctrl+V copies local files into this folder.

In image view, L copies the file on disk to Pictures and skips existing names.
Change **Quick copy folder** under **Preferences → Advanced** or clear the
field to restore the system default.

## External commands

In **Preferences → Controls**, click **Add → External command**. Enter a name
such as “Edit in GIMP” and a command such as `gimp %file%`. Assign an optional
shortcut, then click **OK** and **Apply**. The command appears in the image
context menu.

Use double quotes around program paths or arguments containing spaces. ImPulse
passes `%file%` as the path of the file on disk, without unsaved edits. It starts
the program directly, so use an executable script for shell pipelines.

Use **Edit** to change the name or command. **Remove** lets you unbind a key
or delete the command across all views. Resetting shortcuts keeps the commands.

## Default keyboard reference

Press P to open **Preferences**, then choose **Controls**. Search by category,
name or shortcut. Each action lists its keys and mouse gestures together.
Hover over a shortcut to see the defaults. Use **Add**, **Edit** or **Remove**
to change a binding. Click **Apply** or **OK** to save, including after a reset.
Search includes unassigned actions. **Show more unassigned actions** reveals
them in the list. External commands always appear.

Assigning F to Crop overrides fullscreen in image view and leaves F for
fullscreen in the grid. Remove that binding to restore fullscreen in both views.
Assigning a shortcut within the same context replaces its previous action.

Esc and Enter have fixed roles. You can add shortcuts to enter the folder grid.
There, Enter opens the selection and the arrows, Home, End and PgUp/PgDown move
it. Return and keypad Enter share a binding, even with modifiers. The grid owns
its mouse gestures, including double-click to open and Ctrl+wheel to resize
thumbnails. On an image, double-click also sends the first click.

Other useful defaults depend on the current media. Rebinding Space or Up/Down
in image view changes both uses of that key.

| Context | Keys | Action |
| --- | --- | --- |
| Global | Ctrl+O / Ctrl+Q | Open a file / quit |
| Global | Ctrl+D / Shift+F | Show in file manager / toggle fullscreen info bar |
| Image view | Shift+Left / Shift+Right | Previous / next folder |
| Image view | Home / End | First / last image |
| Image view | I | Image information |
| Image view | Backtick / Ctrl+backtick | Slideshow / shuffle |
| Still image | Space | Toggle fit window / original size |
| Still image | Ctrl+P / W | Print / set wallpaper |
| Image or animation | Shift+Space | Cycle fit modes |
| Image or animation | Up / Down | Scroll vertically |
| Animation or video | Space | Pause / resume |
| Video | Up / Down | Raise / lower volume |
| Video | Ctrl+Right / Ctrl+Left | Seek forward / backward |
| Video | . / , | Step forward / backward a frame |

## Formats and playback

Installed Qt plugins determine which formats and animations you can view.
Typical formats include JPEG, PNG, GIF, BMP, WebP, TIFF and SVG. AVIF, HEIF/HEIC
and JPEG XL need their corresponding plugins. Video playback uses the optional
libmpv player plugin. Video thumbnails also need the standalone mpv executable.

For troubleshooting, include your OS, ImPulse version, installation source,
steps to reproduce and `impulse --build-options` output. This lists compiled
features. Installed plugins can vary. Check session logs under the application
cache's `logs/` directory for personal paths before sharing them.
