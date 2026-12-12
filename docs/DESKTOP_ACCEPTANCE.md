# Desktop acceptance

Run against throwaway images and isolated application configuration/cache.
Record OS, display server, scaling, ImPulse version/revision, package checksum,
GPU and available plugins. Mark each item pass, fail or untested with evidence;
a blank item is not a pass. Automated offscreen checks remain a separate record.

## Native smoke and documentation captures

The instrument can open a real window, deliver native-window Qt key events,
exercise folder/document switching and fullscreen, and capture both views:

```bash
cmake --build build/linux --target flipbench --parallel 4
# --fixture must name a NEW directory for prepare.
build/linux/src/tests/flipbench --scenario prepare \
  --fixture /tmp/impulse-demo-images --files 26 --width 1800 --height 1200
QT_QPA_PLATFORM=wayland build/linux/src/tests/flipbench --scenario capture \
  --fixture /tmp/impulse-demo-images --output build/desktop-linux.json \
  --screenshot build/document.png --grid-screenshot build/folder.png --desktop-check
```

Use `QT_QPA_PLATFORM=xcb` for X11. On Windows, use the configured DLL environment,
the `.exe` filename and `QT_QPA_PLATFORM=windows`. The capture run requires an
exposed, active native window, rejects offscreen/minimal platforms, isolates
settings and closes its own window on completion. These are Qt-injected window
key events, not physical keyboard events. QWidget captures show application
content, not compositor output or window decorations.

## Release checklist

- Open from the file manager, command line and drag/drop, including Unicode and
  space-containing paths. Try an unreadable, missing and malformed image. The
  window should remain usable and explain failures.
- Browse a large folder and hold the next-image key; after release, confirm the
  last requested image appears and old images do not flash back. Watch UI
  responsiveness and memory on the target machine.
- Open folder view, move selection, open the selection, navigate to a parent and
  use the directory tree. Externally rename/replace/delete the selected file;
  check selection, thumbnails and displayed content converge.
- Zoom, fit, pan, enter/leave fullscreen and switch views with keyboard and
  mouse. When suitable hardware is available, optionally repeat on a second
  display and at fractional/HiDPI scaling. Check
  focus, overlays and shortcut editing/persistence after restart.
- Crop, resize, rotate and flip copies of images. Browse away, restart and
  recover a draft. Save and Save As, inspect output in another program, and
  try a source modified externally before save. Verify discard semantics.
- Play representative GIF/WebP/APNG and other advertised animated formats.
  Check timing, pause, seek and loop where supported. Play video through the
  deployed player, check audio and video thumbnails without a developer PATH.
- Exercise clipboard file/image copy and paste, file copy/move with conflicts,
  rename, trash and permanent deletion using disposable files only.
- Print to a file or preview, verify translations/theme legibility, and inspect
  application screenshots for clipped text or missing icons.
- Test the packaged AppImage/Windows installer in a clean environment. On
  Windows cover install, upgrade and uninstall; confirm retained drafts/config.
  Close normally and inspect logs for late delivery, shutdown or plugin errors.

## Current evidence

On 2026-12-12 the local Linux Wayland session passed the native instrument's
window exposure/activation, Right-to-next-image, Enter-to-folder-view,
Enter-to-selected-document and F11 fullscreen round trip. The captured views
are in [document.png](images/document.png) and [folder.png](images/folder.png).
A machine-readable [native smoke record](performance/desktop-linux.json)
records the QPA, Qt version and exercised steps.

On the same date, the Windows 11 development machine (Qt 6.12.1, Windows QPA)
passed the same window activation and key-event sequence. The
[Windows native smoke record](performance/desktop-windows.json) retains the
steps and executable hash. The source build ran on the logged-in desktop via
a temporary interactive scheduled task; the task registration was removed
afterward. SSH-session or offscreen execution was not used as desktop evidence.

Multi-monitor coverage is optional when hardware is available; it is outside
the scope of this development run and is not an outstanding acceptance task.

This covers a source-build smoke run. Physical input,
packaged Linux deployment, playback, printing and the full checklist above
have not been manually accepted in this run. Windows installer acceptance
is also untested here. Existing CI/package verification does not
fill in these manual results. Do not mark a release fully desktop-accepted
until its package-specific checklist has been completed.
