# Bildvy

A fast picture viewer for Windows, built to replace the Photos app for everyday viewing. It is written in C++
against plain Win32, with Direct2D for drawing and Windows Imaging Component (WIC) for decoding. It ships as one
400 KB executable, with no installer and no runtime.

The window appears in about 60–200 ms. A photo is on screen in about 130–330 ms, measured from process start; that
includes decoding a 24-megapixel JPEG. Browsing with the arrow keys is instant, because the neighbouring pictures
are decoded ahead.

![logo](src/logo.svg)

## Viewing

- **Folder browsing.** Pictures are browsed in Explorer's name order, so `img2` comes before `img10`. You can also
  sort by date modified or by size. Use the arrow keys, Page Up/Down, Space, Home/End, the mouse wheel, the mouse's
  back/forward buttons, the arrows on the sides of the picture, or the filmstrip. Browsing wraps from the last picture
  to the first.
- **Zoom.**
  - Ctrl+wheel or a touchpad pinch zooms around the cursor; +/− or the toolbar buttons also work.
  - Ctrl+0 fits the picture to the window, and Ctrl+1 shows it at 100 %.
  - Double-click toggles between fit and 100 %.
  - Drag to pan. Arrow keys pan while zoomed in.
  - Scaling uses high-quality cubic filtering. From 400 % up, pixels are shown sharp.
- **Large pictures.** The first decode is only as big as the window. When you zoom in, Bildvy decodes just the visible
  part of the file at the needed resolution. Memory therefore depends on the size of your screen, not on how many
  megapixels the picture has. Panoramas wider than the 16384-pixel limit for Direct2D bitmaps still show full detail.
- **Orientation.** EXIF orientation (all eight values) is applied when the picture is shown.
- **Colour.** An embedded colour profile, such as Display P3 from phones, is converted to sRGB.
- **Animation.** Animated GIF plays with correct frame disposal and timing. Animated WebP plays too.
- **Transparency.** Transparent pictures are drawn over a checkerboard.
- **Information panel** (I or Alt+Enter): file name, folder, date taken, size in pixels and megapixels, file size,
  type, camera, lens, exposure (aperture, shutter, ISO, focal length), GPS location and date modified. Values are
  formatted by Windows in your language and units.
- **Full screen and slide show.** F11, F or the toolbar button switches to full screen, where the toolbar and cursor
  hide until you move the mouse. F5 starts a slide show at 4 seconds per picture; Space and the arrows skip, and any
  other key stops it.
- **Dark interface.** The title bar, toolbar, filmstrip and panels are dark, like Photos.

## Editing

Edits are non-destructive until you save. The title shows a dot while there are unsaved changes, and Bildvy asks
before you leave an edited picture.

- **Rotate and flip:** Ctrl+R / Ctrl+L, or flip horizontally or vertically from the menu.
  - Saving a rotated or flipped JPEG as JPEG is **lossless**: only the EXIF orientation tag is rewritten, and an Exif
    block is added if the file has none. The compressed image data stays byte-for-byte identical.
- **Crop** (C): drag the handles or the frame. Aspect ratios: free, original, square, 4:3, 3:4, 3:2, 2:3, 16:9 and
  9:16. Enter applies the crop and Esc cancels it.
- **Resize** to exact pixel sizes, optionally keeping the aspect ratio.
- **Adjust colour** (Ctrl+E): brightness, contrast and saturation, previewed live.
- **Undo and redo:** Ctrl+Z / Ctrl+Y. "Undo all changes" is also available.
- **Saving.**
  - Save (Ctrl+S) writes the picture through a temporary file, so a failed save never damages the original.
  - When the format stays the same, camera metadata (EXIF, GPS, XMP, ICC) is kept.
  - Pixels that were turned are written upright, and the orientation tag is reset to match.
  - Save as (Ctrl+Shift+S) writes JPEG, PNG, BMP, TIFF or GIF.
  - Transparent pictures saved as JPEG are flattened onto white.
- **Delete** (Del) moves the file to the Recycle Bin without asking. Ctrl+Z restores it from there.
- **Other actions:**
  - Copy (Ctrl+C) puts the edited picture on the clipboard as a bitmap and as PNG, so transparency survives.
  - Set as desktop background.
  - Show in folder.
  - Open (Ctrl+O), drag and drop, or a path on the command line.

## Formats

Bildvy decodes every format that Windows Imaging Component can decode on the PC:

- **Always available:** JPEG, PNG, GIF, BMP, TIFF, ICO (the largest size is shown), JPEG XR and DDS.
- **With Microsoft's free Store extensions:** HEIC/HEIF, AVIF, WebP, camera RAW and JPEG XL. *About Bildvy* lists
  which extensions are installed. A file that needs a missing extension says which one to install.

## Measured on the development PC

| | |
|---|---|
| Executable | 400 KB |
| Window visible | ~60–200 ms after launch (the PC was busy with other builds during testing) |
| Picture on screen (24 MP JPEG) | ~130–330 ms after launch (process start to first frame) |
| Next picture (prefetched) | ~10–15 ms |
| Memory, no picture | ~14 MB private |
| Memory, browsing a folder | ~35–45 MB private, which includes three window-sized pictures and the filmstrip |
| Memory, 24 MP photo at 100 % | ~45–60 MB private (a full decode would hold ~96 MB for the bitmap alone) |

Bildvy draws with Direct2D's software rasterizer. Loading the GPU driver for hardware drawing cost ~30 MB more memory
and a slower start, and gave no visible benefit for a picture viewer.

## Not supported yet

- Printing and sharing.
- Editing animated pictures. Saving would keep only the first frame, so edits are blocked.
- Pages after the first in a multi-page TIFF.
- Saving as HEIC, AVIF or WebP. Bildvy opens them, but Save as offers JPEG, PNG, BMP, TIFF and GIF.
- Choosing the JPEG quality. Re-encoded JPEGs use quality 92; rotation and flipping alone are lossless.
- Updating the embedded EXIF thumbnail after a crop or resize.
- Watching the folder. Pictures added while Bildvy is open appear after you open the folder again.
- Sorting by date taken.
- Converting to the monitor's own colour profile. Pictures are shown as sRGB.
- A dark theme for dialogs: Resize, Adjust colour, Open and Save as are light.
- A setting for the slide-show interval, which is fixed at 4 seconds.

Not tested yet:

- Full screen and the slide show.
- The clipboard copy.
- Set as desktop background and Show in folder.
- The Open and Save as dialogs.
- Drag and drop.
- Touch-screen pinch.
- Real HEIC, AVIF and RAW files, including HEIC orientation.

## Building

Requires Visual Studio 2022 (or its Build Tools) with the C++ workload. Run:

```
build.bat
```

This compiles and runs the self-test (orientation maths, zoom and pan, crop handles, sort order, colour matrix, GIF
frame composition, JPEG EXIF orientation editing, and coordinate formatting), then builds `build\bildvy.exe`.

| File | What it holds |
|---|---|
| `src/logic.*` | Pure logic shared by the app and the self-test |
| `src/test.cpp` | Self-test |
| `src/imaging.cpp` | WIC decoding (preview, region, thumbnails, GIF/WebP frames), saving, clipboard, metadata |
| `src/main.cpp` | Window, Direct2D drawing, toolbar, filmstrip, info panel, crop tool, dialogs, input |
| `src/bildvy.rc`, `src/resource.h` | Icon, version info, Resize and Adjust dialogs |
| `src/logo.svg`, `src/bildvy.ico` | App logo |
