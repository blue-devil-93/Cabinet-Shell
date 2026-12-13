# Cabinet Shell

**The Windows 95 desktop, rebuilt on top of Windows.**

A taskbar, a Start menu, a desktop and a file manager, written in C++17 and
GTK3. Not a theme. Not a skin. A real shell that possibly replaces Explorer.

## Why

Windows 95 got one thing very right: the desktop was the computer. Files were
where you left them. Programs were one click away. Nothing hid behind a menu
you had to search.

This project puts that idea back on modern Windows, without the 16-bit limits.
Real 64-bit gtk3 programs. Real shortcuts. Real file operations. The old look, the
new machine.

## What you get

28 programs that work together:

|---|---|
| **Cabinet** | File manager with history, thumbnails, drag and drop, Recycle Bin |
| **Shellbar** | Taskbar with Start menu, clock, calendar, auto hide |
| **Desktop** | Wallpaper host with My Computer and Recycle Bin icons |
| **Run** | The classic Run box |
| **Find** | Fast file search with wildcards |
| **Taskman** | Process list with End Task and New Task |
| **Textpad** | Small editor with native Open and Save dialogs |
| **Paint** | Paint Rush, a Paintbrush clone |
| **Calculator** | MATE Calculator port |
| **Imageviewer** | Viewer with slideshow, rotate and wallpaper |
| **Charmap** | Character map |
| **Soundcontrol** | System volume through Core Audio |
| **Archiver** | Zip, RAR, 7z and tar.gz |
| **Mines** | Minesweeper |
| **Lint** | Duplicate and clutter search |
| **Theme** | Theme switcher, live restyle, no restart |
| **killshell** | Stops the shell, even when it is broken |

Plus Control Panel, Monitor Settings, Open With, Uninstall, the notification
area and the System Component Loader.

## Try it

1. Copy the folder to `C:\Cabshell`.
2. register cabinet.reg
3. Start `shellbar.exe` for the bar, or `cabinet.exe` for the files.
4. Start `killshell.exe` to close everything again.

No installer. No service. No admin rights needed just to look.

To make it the shell, point `Winlogon\Shell` at `splash.exe` with the
`cabinet.reg` file in the release. Read the comments inside it first. Set the
value back to `explorer.exe` to get Explorer again.

## Build

MSYS2, MINGW64 shell:

```sh
pacman -S mingw-w64-x86_64-toolchain mingw-w64-x86_64-gtk3 \
          mingw-w64-x86_64-gdk-pixbuf2 mingw-w64-x86_64-libarchive
make
```

The result is a folder of PE32+ x86-64 programs plus `cab-res.dll`, the GTK
DLLs and the theme assets. Keep them together.

## Themes

Every program reads `C:\Cabshell\themes\current\gtk.css`. One file styles the
whole shell, taskbar included. Drop a new folder in `themes\`, pick it in the
Theme Switcher, and every open window changes within two seconds.
The tree ships **11 Fusion**. 95, XP and anything else are just more
folders.

## Status
Beta. The programs build and the file operations are careful, but the binaries
in this repo were cross-compiled and **not yet run on Windows**. Try it on a
spare machine or a virtual machine before you trust it as your daily shell.

## Licence
See [LICENSES.txt] Parts come from other projects and carry
their own terms. The start logo and its font are free of third-party art.
