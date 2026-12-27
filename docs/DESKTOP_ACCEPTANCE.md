# Desktop acceptance

Run against throwaway images and isolated application configuration/cache.
Record OS, display server, scaling, ImPulse version/revision, package checksum,
GPU and available plugins. Mark each item pass, fail or untested with evidence.
Record automated offscreen checks separately.

## Release checklist

- Open from the file manager, command line and drag/drop, including Unicode and
  space-containing paths. Try an unreadable, missing and malformed image. The
  window should remain usable and explain failures.
- Browse a large folder and hold the next-image key. After release, confirm the
  last requested image appears and old images do not flash back. Watch UI
  responsiveness and memory on the target machine.
- Open folder view, move and open the selection, go up a folder and use the
  directory tree. Externally rename, replace and delete the selected file.
  Check selection, thumbnails and displayed content. After deleting the last
  image, add one. Confirm it appears in the grid and only opens on request.
- Zoom, fit, pan, enter and leave fullscreen and switch views with keyboard and
  mouse. Check focus, overlays and shortcut persistence after restart. A second
  display and fractional/HiDPI scaling are optional when hardware permits.
- Crop, resize, rotate and flip disposable images. Check that unsaved edits
  block switching images and closing. Test undo and discard, then confirm
  browsing resumes. Verify Save and Save As in another program.
- Change the original externally. Confirm saving leaves the changed file intact
  and the edits can go to a new PNG. Remove an original during another edit.
  Cancel the prompt, try quitting and check it returns. Try an existing PNG,
  verify its contents survive and retry with an unused name.
- Play representative GIF/WebP/APNG and other advertised animated formats.
  Check timing, pause, seek and loop where supported. Play video through the
  deployed player, check audio and video thumbnails without a developer PATH.
- Exercise clipboard file/image copy and paste, file copy/move with conflicts,
  rename, trash and permanent deletion using disposable files only.
- Print to a file or preview, verify translations/theme legibility, and inspect
  application screenshots for clipped text or missing icons.
- Test the packaged AppImage/Windows installer in a clean environment. On
  Windows verify that upgrade and uninstall preserve configuration and cache.
  Close normally and inspect logs for late delivery, shutdown or plugin errors.
