# Radio Clock (native)

A world-radio alarm clock for the Linux desktop, written in C11 (raylib + libmpv + libcurl). It is a port of the
ESP32-P4 radio alarm clock's 800×480 touch UI, data compatible with [Radio-browser](https://wilyarti.github.io/Radio-browser/).

![Radio Clock: clock screen at scale 1](docs/screenshot.png)

## Build

Ubuntu / Debian:

```sh
sudo apt install build-essential pkg-config libmpv-dev libcurl4-openssl-dev fonts-freefont-ttf
sudo apt install libraylib-dev     # where your release has it (Ubuntu 24.04 does not); otherwise:
sudo apt install libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev
make
```

Fedora:

```sh
sudo dnf install gcc make pkgconf-pkg-config raylib-devel mpv-devel libcurl-devel gnu-free-sans-fonts
make
```

`make` uses the system raylib through pkg-config. Without it (or with `make RAYLIB=local`) it downloads raylib 5.5
into `third_party/` and builds it statically; that needs the X11 / GL headers above (Fedora: `libX11-devel
libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel`).

## Get the data

The world map, search and station lists come from a data set built from a clone of
[Radio-browser](https://github.com/wilyarti/Radio-browser):

```sh
git clone https://github.com/wilyarti/Radio-browser ../Radio-browser
python3 tools/build_map_db.py --site ../Radio-browser -o data
```

This writes `data/radiomap/` (star, geo, world, neigh .bin) and `data/radiodb/` (search.bin, urls.bin), the same
files the ESP32 reads from its SD card. `./data` next to the binary is found automatically.

## Run

```sh
./radioclock                      # uses ./data, or the last --data given
./radioclock --data /path/to/data # remembered in ~/.config/radioclock/config.ini
./radioclock --scale 2            # fixed 1600x960 window (1..4, remembered; default = display DPI scale)
```

The window is a fixed 800N×480N and is drawn 1:1 in device pixels. **F11** (or `--fullscreen`) goes full screen at
the largest whole-number scale that fits. `--no-audio` decodes to a null sink; `help` on stdin lists the console
commands.

## Install

```sh
make install DATA=data      # PREFIX defaults to ~/.local
make uninstall
```

This installs `bin/radioclock`, `share/applications/radioclock.desktop` and the icon (48/128/256 px PNG + SVG)
under `share/icons/hicolor`, and refreshes the desktop and icon caches, so "Radio Clock" shows in the app grid
with its icon (log out and in if it doesn't appear at once). `DATA=` saves the data path in the config so the
launcher finds it. The window's X11 class is `radioclock` (matches `StartupWMClass`) and it sets its own icon.
raylib can't set a Wayland app_id, so on Wayland it runs through XWayland and is matched by WM_CLASS.

## Keys

| key | action |
| --- | --- |
| Space / K | play / stop |
| ← → or P N | previous / next station (the play queue for map / list / search / MIX, else saved slots) |
| ↑ ↓ or − = | volume |
| 1 / W, 2 / Home, 3 / `/`, 4 / V | World map, Clock, Search, Visualiser (VIS again = SPECTRUM ↔ RING) |
| L, T, G | Likes, Trending, Suggested lists |
| H, M | heart (save / remove the playing station), MIX |
| C | slim / full panel |
| A, E, S | Alarm, Stations editor, Settings |
| PgUp / PgDn, mouse wheel | map zoom, list pages |
| F | map FIT |
| F11 | full screen |
| Esc | back / close list |
| Ctrl+Q | quit |

## License

BSD 2-Clause, see [LICENSE](LICENSE). `src/fw/` holds the Radio Map readers from the ESP32 firmware, unchanged.
