<p align="center"><img src="assets/app-128.png" width="96" alt=""></p>
<h1 align="center">Picarina</h1>
<p align="center">Capture, annotate and save images directly into a folder on Windows.</p>
<p align="center"><strong>In development. No public releases yet.</strong></p>

## Save your first image

1. Follow the [build instructions](release/README.md) and run `dist\picarina.exe`.
2. Copy an image or take a screenshot.
3. Open the destination folder in File Explorer, press **Ctrl + Alt + V**, and choose a format. Picarina saves the image in that folder.

You can change the shortcut in Settings or assign a separate shortcut to your favorite format to skip the picker.

In Settings, click the magnifying glass beside **Picarina** in the sidebar or press **Ctrl+K** to search all tabs. Use the arrow keys and **Enter** to jump to a setting, or **Esc** to return.

## Interface language

Open **Settings**, then **General** and **Language**. Choose **English**, **Русский**, or **System default**. The default is English. System default follows the Windows display language and uses English when the display language is unsupported.

The tray and settings update immediately. Reopen a viewer or tool that was already running to pick up the new language. The language used for OCR stays independent.

## Tray icon

In **Settings** > **General** > **Tray icon**, choose what happens when you left-click, double-click, middle-click or right-click the icon. Pick a command, a workflow, **Show tray menu** or **Do nothing**. Changes apply immediately.

By default, double-click opens Settings and right-click opens the menu. The other two clicks do nothing. **Shift + right-click** always opens the menu. To make a single left-click respond immediately, set double-click to **Do nothing**.

Choose **Customize** in the tray menu. Use the plus button beside any command, workflow or submenu to move it to **Quick access**. Click a submenu's name to browse its commands. Use the up and down buttons to reorder shortcuts or the minus button to return an item to its original section. Changes are saved immediately. Choose **Done** to run commands again.

If you unpin the default shortcuts, **Capture area** and **Record screen** return to **Capture**. Find **Recognize text in area** under **Text and QR** and **Paste as PNG** under **Extras** > **Clipboard and pins**.

## Take a screenshot

Right-click the Picarina tray icon and choose **Capture area**. Hover to highlight a whole window and click to capture it. Click the desktop to capture the monitor under the pointer, including its taskbar. Drag to select a free rectangle. Press **F1** to show or hide the shortcuts. Picarina captures the visible pixels from the moment you started the capture, including anything covering the target.

- For nested controls, enable **Capture** > **General** > **Snap to controls inside windows**. Hover over a control and click to copy it. Scroll up to select a larger enclosing panel or window, or down for a smaller element.
- The round magnifier follows the pointer. Its white square marks the exact pixel at the intersection of the blue guides. Press **Ctrl+L** to hide or show the magnifier. The size and coordinates stay visible near the pointer either way. Coordinates are relative to the primary monitor and can be negative on other monitors.
- Drag in any direction to select an exact area, even across monitors. Release to copy it. The guides and magnifier stay out of the screenshot.
- Press **Space** to capture all monitors or the **backtick** key to capture the monitor under the pointer. **Enter** confirms the current selection. Press **Esc** or right-click empty space to cancel.

Automatic selection uses native window bounds and Windows UI Automation. Apps that don't expose individual controls may only highlight a panel or the entire window.

Choose **Capture** > **Capture full desktop** in the tray to copy all monitors immediately. Assign either action under **Settings** > **Hotkeys** > **Quick setup**. Both shortcuts start unassigned.

When you assign a shortcut that opens the area selector, Picarina prepares the fonts and controls in the tray. It draws them into a small bitmap so the selector can open quickly without keeping a graphics device ready. Picarina reads the screen only when you request a capture. Opening a file in the standalone viewer still leaves the tray app closed if it was not running.

Paste the screenshot into another app with **Ctrl + V**. To save a file, open a folder in File Explorer and use **Ctrl + Alt + V** (or your custom paste shortcut). By default a capture stays on the clipboard. The preview card lets you edit, pin or save that particular frame, even if the clipboard has since changed. Open **More actions** to run a workflow on that frame or use **Choose actions** for a one-time combination. The card stays open while you choose. **Esc** goes back.

### Annotate before capturing

Choose a tool on the top bar or press its shortcut. For example, press **A** and drag an arrow, press **T** and type a label, then press **Enter** to apply the text. Press **Tab** and drag the area to capture. The finished image includes the marks and excludes the controls. To frame the area first, press **F2**, select the area, add annotations, and press **Enter**.

| Tools | Shortcuts |
| --- | --- |
| Region and object selection | **Tab** region, **V** select, move or resize a mark |
| Drawing | **R** rectangle, **E** ellipse, **L** line, **A** arrow, **F** freehand |
| Labels | **T** text, **O** speech balloon, **N** numbered step |
| Content | **I** image, **D** or **X** clone, **J** emoji, **K** cursor |
| Effects | **H** highlight, **W** smart eraser, **B** blur, **P** pixelate, **M** magnify, **S** spotlight |

Hover for shortcuts. Drag the grip to reposition the toolbar, double-click it to reset, or use **Ctrl+wheel** over the toolbar to resize the buttons. **Ctrl+H** hides or shows the controls. Middle-click toggles between the last annotation tool and region selection.

The bottom bar edits the active tool or selected mark. Use **Ctrl+Z** to undo, **Ctrl+Y** or **Ctrl+Shift+Z** to redo, **Ctrl+D** to duplicate and **Delete** to remove the selected mark. **Ctrl+Shift+C**, **Ctrl+X** and **Ctrl+V** copy, cut and paste marks. Effects that depend on the underlying pixels stay local to the capture.

**Ctrl+C** finishes the capture and copies the result with all marks. A fixed region takes priority. Without one, this copies the highlighted target in region mode or the entire desktop while annotating. The standalone editor uses **Ctrl+C** for the complete image, too.

Before selecting a region, choose **Ctrl+E** to open the result in Studio, **Ctrl+S** to save, **Ctrl+P** to pin, **Ctrl+O** for OCR or **Q** to read a QR code. **Ctrl+Tab** samples a pixel and **Ctrl+Shift+Tab** samples text color.

## Pick a screen color

Choose **Capture** > **Screen color picker** in the tray. A swatch and HEX value follow the pointer, even over playing video. Scroll up to freeze and enlarge a small patch. Move over the grid or use the arrow keys, then click to copy the pixel in your configured format. Scroll all the way down or leave the grid to resume live sampling.

Drag without zoom to average an area. **Shift+click** samples contrasting text nearby. Press **F1** for shortcuts or **Esc** to cancel.

## Capture and editing tools

Open **Settings** and choose **Viewer**, **Capture**, **Recording** or **Converter**. Switches and menus apply immediately. Press **Enter** or leave an input to save its value. Automatic element detection is off by default under **Capture** / **General**.

Open **More actions** on a capture preview to choose a workflow or customize just that screenshot. **Edit** opens the finished image without repeating effects or file actions.

Right-click the tray icon and choose **Image editor** to open a file, project, clipboard image, new capture or blank canvas. In the editor, use **Image** for effects, backgrounds, background removal, color analysis, resizing, rotation and pinning. The most common actions also appear on the toolbar when space permits.

Right-click the canvas to paste an image as a layer, access hidden tools or switch tabs. Right-click a layer on the canvas or in the inspector to duplicate it, move it by an exact number of pixels, change its stacking order or edit its properties. **File** also contains capture settings and tab navigation. Press **Esc** or click outside the menu to dismiss it.

**Capture** contains screenshot and recording commands. Choose **Recognize text in area** and drag over text to copy it to the clipboard. **QR codes** contains the commands to scan and create codes. If you unpin text recognition, the submenu becomes **Text and QR**. **Workflows** lists your saved actions. **Extras** contains file, batch and system utilities and the manual update check. An available update appears directly in the tray menu.

Picarina runs editing and advanced capture tasks in short-lived native workers. Ordinary clipboard captures can finish entirely in the capture window.

| To do this | Use |
| --- | --- |
| Fine-tune a region | Press **F2** before selecting. Drag the handles, then press **Enter**. |
| Open the full desktop in Studio | Press **F3** during ordinary area capture. Use **C** in the editor to crop. |
| Capture a long page | Choose **Capture** > **Scrolling capture down**, then select just the scrolling area. |
| Grab text or a QR code | Press **Ctrl+O** or **Q** during area capture and select the content. |
| Assign an action or named workflow | Open **Settings** > **Hotkeys** > **Add hotkey** > **More capture tools**. |

In the main window, choose **Capture** (Ctrl+4). The tray command **Capture** > **Capture settings** opens this same tab. Changes apply immediately. For text and number fields, press **Enter** or leave the field to save the value.

Set your default outputs in **Capture** > **After capture**. Use **Workflows** for separate sources, destinations and processing. Editable projects can contain the original pixels under annotations. For sensitive material, use **Solid redaction**, check the rendered image and export a flattened PNG.

**Record screen** sits at the top level of the tray menu next to capture. It records a selected area or window to MP4 using the built-in `clot-win` recorder compiled into `picarina_codecs.dll`, with no FFmpeg or standalone `clot.exe` required. Run the command again to finish the recording or use the trash button to discard it. Window mode uses Windows Graphics Capture and never falls back to desktop capture. Open **Recording** (Ctrl+5) in Settings. The **General** section includes the audio source (`none`, `system`, `mic`, `both`), microphone selection, native resolution (default) or a 1080p or 4K limit, H.264 or HEVC, click zoom and click highlights. System audio captures the entire audio device, and HEVC depends on an available encoder.

By default, finishing an MP4 or GIF saves it to the capture folder and copies the file. Press **Ctrl+V** in a chat that accepts file attachments. Under **Recording** > **After recording**, choose **Save and copy**, **Save only**, **Copy only** or **Ask every time**. **Copy only** uses a temporary file. You can also click **Copy** on the recording notification, even in **Save only** mode.

Enable **Settings** > **Recording** > **General** > **Confirm before recording** to wait after selecting an area or window. Adjust the audio on the panel, then click **Start** or press the recording shortcut again. The countdown starts only after confirmation. Close the panel to cancel. This option is off by default and also applies to silent GIF recording.

Picarina remembers the microphone and system audio buttons for the next MP4, even if you cancel. With **Record mic and system separately** enabled, both sources are captured and the buttons select the default export mix.

Under **Recording** > **Mouse highlight**, choose which clicks to highlight and adjust the halo, colors and duration. The tray command and global shortcut also work outside a recording.

Choose **Capture** > **Record screen as GIF** to record an area without sound. Use **Extras** > **Video and GIF** to trim a video or GIF, convert a video, make a GIF from images or create video thumbnails. GIF recording and video processing require a local FFmpeg installation. Recording MP4, trimming GIFs and making GIFs from images work without FFmpeg.

**Extras** > **Image utilities** includes comparison, contact sheets and batch processing. **Copy without metadata** re-encodes each image and exports only the first frame of an animation. Your existing keyboard shortcuts, pinned commands and CLI commands still work.

See the [capture guide and command reference](CAPTURE.md) for shortcuts, privacy, optional dependencies and workflow examples.

## View images

Right-click an image, choose **Open with** and select **Picarina**. By default, the image opens full screen over a dimmed desktop. Click the dark area around the image to switch to a regular window. Press **F11** to toggle full screen.

In narrow windows, open **More tools** on the top toolbar to find commands that don't fit. A blue button marks an active tool. If that tool is in **More tools**, the menu shows a checkmark beside it.

Press **E** to open the displayed image in the editor. Changes are saved as a copy by default.

Press **M** or click the information button to see the file details and available photo metadata. The panel follows the current image as you browse. Scroll for more fields, hover over a shortened value to read it, or click a row to copy the full value. Press **M** again to close the panel. Windows supplies the available fields, such as date taken, camera, lens, shutter speed, aperture and ISO.

Press **Ctrl+Shift+C** or click **Copy image** to copy the current frame at full resolution, including rotation and transparency. Zoom, overlays and text selections are excluded. Both commands are also available by right-clicking the image. **Ctrl+C** still copies selected text, the sampled color or the active inspection result.

Scroll over the filmstrip to switch photos, click a thumbnail or use the left and right arrow keys. The strip glides to the latest selection, even when you reverse direction or skip several photos at once. Partly visible thumbnails at either edge are clickable. The selected thumbnail settles in the center, including the first and last file. Press **H** to hide the toolbar, thumbnails and status bar while browsing. Press **H** or **Esc** to show them again.

Right-click a photo to browse adjacent images, control GIF playback, work with recognized text or copy the pixel or text color at the original click. The same menu offers measurement controls while the ruler is active. **Shift+F10** opens the menu from the keyboard.

Drop an image or folder onto the viewer to open it in the same window. For a folder, the viewer opens the first image in the chosen order. **Ctrl+V** opens a copied image, a file from Explorer or a full file path. Pasted pixels stay in memory without creating a file.

Right-click a photo for file commands. **Ctrl+L** reveals the file in Explorer, **Ctrl+Shift+P** copies its full path, and **Ctrl+Shift+F** copies the file itself. **F2** renames the file. **Delete** asks for confirmation before requesting the Windows Recycle Bin on a local fixed drive. File commands apply only to images backed by a file.

Open **Settings** > **Viewer** to customize new viewer windows. Reopen an image to apply changes to an existing window.

- Under **Browsing**, choose **Date modified** (oldest first by default), **Date taken**, **Date created**, **File name** or **File size**. Turn on **Descending order** for newest first, reverse name order or largest first. Names sort naturally, so Photo 2 comes before Photo 10.
- **Date taken** reads EXIF metadata in the background. Files without a readable capture date use their modification time. Scanning large folders can take longer in this mode.
- Turn on **Loop through folder** to go past either end. Enable **Browse with the mouse wheel** to switch photos over the image and use **Ctrl + wheel** to zoom.
- **Use File Explorer order** follows a matching open folder when Windows exposes its item order. The configured sort is the fallback. Press **F5** to reload the current file and folder after changing the order in Explorer.
- **Refresh folder automatically** tracks changes to the current folder. **Preload nearby photos** prepares up to two neighboring still images when idle, subject to available memory and decoder support. Both are on by default. Cloud placeholders are skipped during preloading.
- Under **Display**, choose whether to start with controls hidden, open full screen and use 100% zoom. Enable **Keep zoom and position** to compare the same detail as you move between shots.

By default, scroll over the image to zoom around the pointer. Drag from anywhere outside recognized words to pan. Double-click outside text to reset the view and press **Esc** to close. The viewer leaves the file untouched.

Animated GIFs play automatically. Press **Space** to pause, resume or replay a finished animation. Pause on a frame to select text or sample a color. Filmstrip thumbnails stay still.

Picarina reads text in the background using the OCR languages installed in Windows. Once the pointer becomes a text cursor, drag to select a character, part of a word or multiple lines. A single click clears the selection. Double-click to select a whole word. Press **Ctrl+A** to select all recognized text, **Ctrl+C** to copy the selection and **Esc** to clear it. Moving across text during a pan keeps panning.

Recognition runs locally. Picarina caches up to 128 results encrypted for your Windows account. To clear them, close the viewer and delete the files in `%LOCALAPPDATA%\Picarina\OCR`.

Use the top toolbar to zoom, see actual pixels (**1**), fit the image (**0**) or rotate the view clockwise (**R**). Hover over the image to see the original pixel color. Click the color value or press **Ctrl+C** with no text selected to copy it. For repeated sampling, toggle the eyedropper with **I** and click pixels to copy them. **Esc** exits the eyedropper first.

The color menu defaults to HEX. Your last choice of HEX, HEXA, RGB, RGBA, HSL or OKLCH is saved for future windows. HEXA and RGBA include the pixel's original opacity.

The bottom bar shows the format, pixel dimensions, file size and current zoom. It also shows simple aspect ratios and flags images with transparent pixels. Narrow windows give priority to dimensions and zoom.

To open images by double-clicking, go to **Viewer** (Ctrl+3), find **Default image viewer** and click **Choose defaults**. Select Picarina for the file types you want in Windows Settings. The installer registers Picarina automatically. Portable users can register it with the same button.

The viewer supports SVG and all of Picarina's conversion formats. Windows image codecs can add more types, including HEIF and camera RAW. After installing a codec, click **Choose defaults** to refresh the list.

### Pin and inspect images

Press **P** to pin the picture above other windows without the toolbar or filmstrip. Drag to move, scroll to resize, and use **Ctrl+wheel** to adjust opacity. Right-click for opacity presets and window controls. Double-click or press **P** again to return to the viewer. **Esc** closes the pinned picture.

Use the toolbar or these shortcuts to inspect an image. Right-click the eyedropper or open the color format menu for more sampling modes. While inspecting, the filmstrip shows instructions and results. **Esc** returns to browsing. Starting an inspection pauses an animated GIF on its current frame.

| Key | Tool | How to use it |
| --- | --- | --- |
| **L** | Ruler | Hover over a gap or object to measure it in source pixels. **Shift+wheel** up detects subtler edges, down ignores more noise. The level starts at 5 of 10 per window. Click to lock or unlock the measuring point. **Ctrl+C** copies the dimensions. Scroll without Shift to zoom. |
| **I** | Pixel | Click to copy the original pixel color. |
| **T** | Text color | Click near a letter to copy a contrasting stroke from the surrounding 17 by 17 pixels. Works best on plain backgrounds. |
| **A** | Average color | Drag over a rectangle and release to copy the mean of its color and alpha channels. |
| **C** | Contrast | Click one color and hover over another for the WCAG contrast ratio and text rating. Click again to copy. Transparent pixels use the viewer background. |
| **Q** | QR reader | Scan the image locally. Press **Q** again to cycle through multiple results. Click the result or press **Ctrl+C** to copy the full text. Links never open automatically. |

## File Explorer previews

Under **Viewer**, enable **SVG thumbnails**, **JPEG XL thumbnails**, or both. Choose medium or larger icons in File Explorer and allow thumbnails in Folder Options. Enable **File Explorer preview pane** to preview both formats with **Alt+P**.

When you enable thumbnails, Picarina refreshes existing thumbnails for that format in the background. It checks the desktop, open File Explorer folders and files indexed by Windows Search on local fixed drives. Files in closed, unindexed folders may keep older thumbnails. Open the folder and toggle the format off and on to refresh them.

The switches apply to the current Windows user. Previews work with Picarina closed. Turn a switch off to restore the previous provider. Changing previews leaves your default apps and context menu alone.

## Convert existing files

- **In File Explorer**, right-click an image and choose **Convert with Picarina**. On Windows 11, you may need to select **Show more options** first.
- **For a batch**, open **Converter** (Ctrl+6) or drag files into Picarina, choose a format, and click **Convert**. Picarina saves copies next to the originals and adds a suffix if a name is taken.
- **For repeated exports**, save your settings as a preset.

Picarina reads and writes PNG, JPEG, WebP, BMP, GIF, ICO, AVIF, TIFF, and JPEG XL. It can also convert SVG files to raster images. All image processing runs locally.

## Development

Picarina builds with [blood-ui-d3d11](https://github.com/vertopolkaLF/blood-ui-d3d11) by default. The [renderer guide](native/d3d11/README.md) covers the Direct3D 12 fallback, tests and performance measurements.

[Build, test, and release Picarina](release/README.md) · [Report an issue](https://github.com/vertopolkaLF/picarina/issues/new)

When reporting a bug, include your Picarina and Windows versions, the input and output formats, and the steps to reproduce it.

## Shared recording engine

Clot owns the Windows recorder, live audio switching and lossless video remux.
Picarina owns the controls, recording session and review dialog. Window and
full-monitor recording can use D3D11 when zoom and click effects are disabled.
The codec build checks the vendored tree against its Git subtree import.

Make engine changes in clot-win. From a clean Picarina checkout, import a
committed revision and run the host checks.

    python codecs/vendor/clot/sync.py --update ../clot-win --ref v0.5.0
    python tools/Check.py
    powershell -File tools/Codecs.ps1 -Destination dist/check -Test
