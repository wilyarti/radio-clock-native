# Radio clock: Linux desktop port (C11)

A desktop build of the esp32RadioAlarmClock P4 touch UI, written entirely in C11: **raylib** draws the UI,
**libmpv** decodes the streams, **libcurl** fetches trending / flagged lists. The firmware's Radio Map readers
(`../src/rm_data.c`, `rm_parse.c`, `rm_history.c`) are compiled unchanged, so the SD-card formats are shared.

The UI is drawn on the firmware's 800×480 canvas (same coordinates as `src/ui_p4*.cpp/.inl`). The window is a
fixed 800×480, or 800N×480N with `--scale N` (1..4), and is rendered at exactly 1:1 device pixels: the canvas is
drawn at the whole-number scale N straight into a framebuffer-sized texture and copied without any stretching or
filtering, fonts are rasterised once at that size and text sits on whole pixels. Full screen (F11 / `--fullscreen`)
centres the canvas at the largest whole-number scale that fits, with black bars — never a fractional stretch.
The mouse is the finger; there are keyboard shortcuts too.

## Build and install (Ubuntu / Debian)

```sh
sudo apt install build-essential pkg-config libmpv-dev libcurl4-openssl-dev fonts-freefont-ttf
sudo apt install libraylib-dev        # if your release has it (Ubuntu 24.04 does not); otherwise:
sudo apt install libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev
cd ~/IdeaProjects/esp32RadioAlarmClock/linux
make                                  # system raylib via pkg-config, or downloads + builds raylib 5.5 itself
make install DATA=../tools/out        # ~/.local: binary, app-grid entry, icons; DATA is remembered
```

## Build and install (Fedora)

```sh
sudo dnf install gcc make pkgconf-pkg-config raylib-devel mpv-devel libcurl-devel gnu-free-sans-fonts
cd ~/IdeaProjects/esp32RadioAlarmClock/linux
make
make install DATA=../tools/out
```

(`mpv-devel` is the Fedora name; it also provides `mpv-libs-devel`.) Without `raylib-devel`, `make RAYLIB=local`
downloads raylib 5.5 into `third_party/` and builds it (needs `libX11-devel libXrandr-devel libXinerama-devel
libXcursor-devel libXi-devel mesa-libGL-devel`).

`make install` puts `radioclock` in `$PREFIX/bin` (PREFIX defaults to `~/.local`), `radioclock.desktop` in
`$PREFIX/share/applications` and the icon (48/128/256 px + SVG) in `$PREFIX/share/icons/hicolor`, then refreshes
the desktop and icon caches. "Radio Clock" then shows in the GNOME / KDE app grid; log out and in if it doesn't
appear at once. `DATA=` writes `data_dir=` into `~/.config/radioclock/config.ini` so the launcher finds the maps
(alternatively run it once from a terminal with `--data DIR`, which is remembered). `make uninstall` removes the
files again (your settings stay). Run without installing: `./radioclock --data ../tools/out`.

The window's X11 class is `radioclock` (matches `StartupWMClass` in the .desktop file) and it sets its own icon.
On Wayland sessions the app runs through XWayland: raylib can't set a Wayland app_id, so where GLFW offers both
it is asked for its X11 backend, which GNOME matches by WM_CLASS.

## Data

`--data DIR` points at the same tree the SD card has:

```
DIR/radiomap/  star.bin geo.bin world.bin neigh.bin   (tools/build_map_db.py)
DIR/radiodb/   search.bin urls.bin                    (search, lists, MIX)
```

Without `--data` it uses the last one given (saved in the config), else `../tools/out` or `../tools/sdcard`
next to the binary, else `./tools/out`. Keep the path under ~120 characters (the shared `rm_data.c` builds
file paths in a 160-byte buffer). The dataset hash check (star.bin vs search.bin vs neigh.bin, `RMSET1`) runs at
start: Settings shows "matching" or "OUT OF DATE", and the world map shows the same warning as the firmware.

## Run options

```
--data DIR      data set (remembered)
--scale N       window of 800N x 480N pixels, N = 1..4 (remembered). Default: the display's DPI scale
                (X11 Xft.dpi / GLFW content scale), so a 2x HiDPI screen gets a real 1600x960 window
--fullscreen    full screen, centred at the largest whole-number scale that fits (F11 toggles)
--no-audio      decode with mpv but send the sound to a null sink (headless / tests)
--no-resume     do not resume the last stream
```
(`--width` / `--height` from the first version are accepted but ignored.)

Settings, stations, alarm, volume, mode etc. live in `~/.config/radioclock/config.ini`
(`$XDG_CONFIG_HOME/radioclock`), listen history in `history.bin` next to it.
Fonts: FreeSans (then DejaVu / Liberation / fc-match); override with `RADIOCLOCK_FONT=/path/regular.ttf`
and `RADIOCLOCK_FONT_BOLD=/path/bold.ttf`.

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

## Console (stdin)

Type commands in the terminal that started it (`help` lists them all; every command comes from one table in
`src/console.c`): `mode`, `play [url|name]`, `stop`, `station N`, `next`, `prev`, `vol 0-21`, `volume 0-100`,
`alarm HHMM [vol]`, `alarmOff`, `alarmStatus`, `alarmTest`, `listStations`, `addStation N url`, `nowPlaying`,
`trending`, `history`, `foryou`, `suggested`, `similar`, `heart`, `mix [uuid]`, `playuuid`, `search`,
`worldmap`, `vis [spectrum|ring|ringpal [lock|auto|0-3]|timeout N]`, `screenshot file.png`, `stats`, `quit`.

## How the audio works

mpv decodes to signed 16-bit 44.1 kHz stereo PCM into a FIFO (`ao=pcm`); a reader thread fills a ring buffer
and raylib's audio stream (miniaudio: PipeWire / PulseAudio / ALSA) plays it, so the visualiser analyses
exactly what you hear. Two styles, ported from `src/visualiser.cpp`: SPECTRUM (2048-point FFT, 64 log bands,
68 dB adaptive window, falling peak caps) and RING (96 radial spokes of round discs around a bass-pulsed circle,
the firmware's 54 dB auto-gain with +3 dB/octave treble tilt, four clock-face palettes cross-fading every 24 s). If no sound device
opens, or with `--no-audio`, a null sink consumes the PCM at the real-time rate so streams still run.
Volume is applied by mpv (firmware scale 0..21).

## CPU

No busy loop: raylib's frame pacing is off and the loop sleeps; input is polled every 15 ms and a frame is drawn
only when something changed or the screen needs it (clock: once a second on the second; world map and lists:
once a minute; visualiser: 30 fps; dragging: 60 fps).
