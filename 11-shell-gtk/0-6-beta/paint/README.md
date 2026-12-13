# Paint Rush 1.8

A small paint program for Windows and Linux, written in **C++17** with **GTK 3**
and built with **g++**. It reproduces **old Paintbrush** — Microsoft Paintbrush
for Windows 3.1 and the PC Paintbrush line it came from — and nothing that came
later.

The layout was checked against **XPaint** (and its GNOME port **gpaint**),
**KolourPaint** and the early **GNOME Paint** versions: same idea of a simple
toolbox beside the canvas, colours in a strip underneath it, same
left-button/right-button behaviour, same one-window workflow. Only the
Paintbrush tool set is implemented.

## What "old Paintbrush" means here

The 18-tool tool box, exactly as Paintbrush 3.1 had it: two columns of nine
big 48 px pixel pictures, no labels —

| | |
| --- | --- |
| Scissors | Pick |
| Airbrush | Text |
| Colour eraser | Eraser |
| Fill (paint roller) | Brush |
| Curve | Line |
| Rectangle | Filled rectangle |
| Rounded rectangle | Filled rounded rectangle |
| Ellipse | Filled ellipse |
| Polygon | Filled polygon |

Around that:

- **Line size box** — 1, 2, 3, 5 and 8 pixels, used by every drawing tool
- **Brush shapes** — round, square, slash and backslash nibs
- **Hard pixel edges** — no antialiasing, as on the original
- **Colour bar** under the canvas with the two colour squares and the
  **28-colour palette** in two rows of 14; left-click sets the primary colour,
  right-click the secondary, double-click edits a palette entry
- **Left/right mouse buttons** — the left button draws with the primary colour,
  the right button with the secondary; filled shapes outline in one and fill
  with the other
- **Cut-outs** — Scissors selects an irregular area, Pick a rectangle; drag the
  cut-out to move it (it leaves the secondary colour behind), or use Cut, Copy,
  Paste, Clear selection
- **Curve** — the early-AzPainter bezier tool: click to place anchor points and drag while clicking to pull out a bend. Every anchor and its two handles stay grabbable, so you can bend the line afterwards, before it is stamped with `Enter` or a double-click. A plain click leaves a straight segment; dragging the opposite handle bends it. Hold `Shift` while dragging a handle to break the smooth join and make a corner
- **Fill** — flood fill a closed area
- **Colour eraser** — drag over pixels of one colour and they become the other
- **Zoom In / Zoom Out** — 25 %, 50 %, 100 %, 200 %, 400 %, 800 %, with an
  optional pixel grid. From 100 % up the picture is drawn with hard pixels, one
  image pixel per block of screen pixels, so it never blurs and the grid lines
  fall exactly on pixel borders; below 100 % the picture is smoothed, so a
  squeezed image keeps its detail instead of losing rows and columns
- **Image Attributes** — change the picture size in pixels
- **Pick menu** — flip horizontal, flip vertical and invert colours, applied to
  the current cut-out (or the whole picture when nothing is selected)
- **Undo / redo**, 24 steps
- **Windows bitmap (.bmp) and PNG** — BMP is the default, as in Paintbrush
- **Native file dialogs** — Open and Save As use the desktop's own file
  picker instead of a look-alike
- **48 px tool icons** — every tool is a real 48 x 48 pixel picture, two
  columns of nine as in the original tool box; its name and description stay
  in the tooltip (see [Tool icons](#tool-icons))

### Interface touches from AzPainter

AzPainter 2 is a much later program, so its tools, layers and effects stay
out. Only its way of moving around a picture is borrowed:

- the wheel zooms around the pointer, so the pixel you point at stays put
- a zoom picker in the side panel (25 %, 50 %, 100 %, 200 %, 400 %, 800 %) beside the
  View menu entries
- drag the picture with the middle mouse button, or hold Space and drag
- the pointer shows an outline of the brush size while you work
- the side panel previews the current nib
- the Curve tool keeps its anchor points and handles on the canvas and
  draggable until you stamp the path, as AzPainter's early bezier tool did

Everything else — the 18 tools, the palette, the cut-outs — is still exactly
Paintbrush.

### Deliberately not included

These belong to later Paint versions or to the other programs, not to old
Paintbrush: the eyedropper/colour picker, the pencil tool, rotate, greyscale,
brightness/contrast and other image effects, transparency, layers, antialiased
shapes, multiple documents and printing.

## Tool icons

Every tool has a picture in the style of the Paintbrush 3.1 tool box: chunky
bitmap art, drawn on a 24 × 24 grid with the Windows 16-colour palette and
scaled up 2× to 48 × 48 pixels without any smoothing. Hard black outlines, grey
and white fills, square pixels — the look of the original set, not modern
rounded line art. Filled and outline shapes are drawn as solid black and as
black outlines respectively, exactly as in the old tool box.

The PNG files live in the `icons/` folder of the source tree, and are also
packed into a separate library that Paint Rush loads when it starts:

| | |
| --- | --- |
| Windows | `paintbrush-icons.dll` |
| Linux | `libpaintbrush-icons.so` |

Keep the library next to the program. If it is missing, Paint Rush reads the
PNG files from an `icons/` folder beside the executable instead, and if those
are missing too it falls back to plain text tool labels, so it never refuses to
run.

To change an icon, edit its drawing in `tools/make_icons.cpp` and run
`make icons` (needs cairo, for writing the PNG files), or simply replace a PNG
in `icons/` and rebuild the library with `make`; `icons/contact-sheet.png`
shows all eighteen at once.

## Build on Windows (MSYS2 + MinGW, g++)

1. Install [MSYS2](https://www.msys2.org/).
2. Open the **MSYS2 UCRT64** terminal (not the plain MSYS one):

   ```bash
   pacman -S --needed mingw-w64-ucrt-x86_64-gtk3 mingw-w64-ucrt-x86_64-toolchain
   ```

3. In the project folder:

   ```bash
   make            # creates PaintRush.exe and paintbrush-icons.dll
   ./PaintRush.exe
   ```

   Or run `build.bat` from a command prompt that has the UCRT64 `bin` folder in
   its `PATH`.

The exe is linked with `-mwindows` (no console window) and with the MinGW C++
runtime linked statically, so it does not need `libstdc++-6.dll`. It still needs
the GTK 3 DLLs: run `ldd PaintRush.exe` and copy the `mingw64/bin/*.dll` files
it lists next to the exe before handing it to someone without MSYS2.

> Using the **MINGW64** terminal instead of UCRT64? Swap the package names:
> `mingw-w64-x86_64-gtk3` and `mingw-w64-x86_64-toolchain`.

## Build on Linux

```bash
sudo apt install build-essential pkg-config libgtk-3-dev   # Debian / Ubuntu
make            # creates paint-rush and libpaintbrush-icons.so
./paint-rush
```

## Release package

```bash
make dist      # creates paint-rush-1.8.tar.gz
```

The tarball holds one folder, `paint-rush-1.8/`, with `paint.cpp`, `iconpack.cpp`,
`iconpack.h`, `Makefile`, `build.bat`, this README, the `tools/` sources and the
`icons/` PNGs. Unpack it and run `make` inside.

## Controls

| Action | Shortcut |
| --- | --- |
| Scissors / Pick | `M` / `S` |
| Airbrush / Text | `Y` / `T` |
| Colour eraser / Eraser | `O` / `A` |
| Fill / Brush | `F` / `B` |
| Curve / Line | `V` / `L` |
| Rectangle / Filled rectangle | `R` / `Shift+R` |
| Rounded / Filled rounded rectangle | `U` / `Shift+U` |
| Ellipse / Filled ellipse | `E` / `Shift+E` |
| Polygon / Filled polygon | `G` / `Shift+G` |
| Line size − / + | `[` / `]` |
| Zoom in / out / normal | `Ctrl++` / `Ctrl+-` / `Ctrl+0` |
| Zoom around the pointer | `Ctrl` + wheel |
| Pan the picture | middle-drag, or `Space` + drag |
| Close polygon | `Enter` or double-click |
| Curve: add an anchor / grab a point or handle | click / drag it |
| Curve: stamp it onto the picture | `Enter` or double-click |
| Cancel polygon, curve or cut-out | `Esc` |
| Undo / Redo | `Ctrl+Z` / `Ctrl+Y` |
| Cut / Copy / Paste | `Ctrl+X` / `Ctrl+C` / `Ctrl+V` |
| Select all | `Ctrl+A` |
| Delete selection | `Del` |
| New / Open / Save / Save As | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` / File menu |
| Quit | `Ctrl+Q` |

## Files

- `paint.cpp` — the whole program (C++17, GTK 3)
- `iconpack.cpp`, `iconpack.h` — the icon library, loaded at run time
- `icons/` — the eighteen 48 px PNG tool icons and a contact sheet
- `tools/make_icons.cpp` — draws the icons (`make icons`)
- `tools/png2c.cpp` — embeds the PNGs in the icon library
- `Makefile` — builds with `g++` on MSYS2 or Linux, and makes the tarball
- `build.bat` — builds from a Windows command prompt
- `README.md` — this file

## Credits

The tool set, palette and behaviour follow Microsoft Paintbrush for Windows 3.1
(PC Paintbrush, ZSoft). The surrounding layout owes a debt to XPaint, gpaint,
KolourPaint and GNOME Paint; the navigation touches (pointer-anchored zoom,
panning, brush outline and nib preview) follow AzPainter 2. This program
shares no code with any of them.
Licensed under the MIT licence.
