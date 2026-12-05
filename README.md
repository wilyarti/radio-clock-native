# Radio clock: Linux desktop port (C11)

A desktop build of the esp32RadioAlarmClock P4 touch UI, written entirely in C11: **raylib** draws the UI,
**libmpv** decodes the streams, **libcurl** fetches trending / flagged lists. The firmware's Radio Map readers
(`../src/rm_data.c`, `rm_parse.c`, `rm_history.c`) are compiled unchanged, so the SD-card formats are shared.

The UI is drawn on the firmware's 800×480 canvas (same coordinates as `src/ui_p4*.cpp/.inl`) and scaled to the
window: resizable, aspect kept, letterboxed, re-rendered at the window's resolution so text stays sharp.
The mouse is the finger; there are keyboard shortcuts too.

## Build (Fedora)

```sh
sudo dnf install gcc make pkgconf-pkg-config raylib-devel mpv-devel libcurl-devel gnu-free-sans-fonts
cd ~/IdeaProjects/esp32RadioAlarmClock/linux
make
./radioclock --data ../tools/out
```

(`mpv-devel` is the Fedora name; it also provides `mpv-libs-devel`.) If your Fedora has no `raylib-devel`, or
you want a static raylib, `make RAYLIB=local` downloads raylib 5.5 into `third_party/` and builds it (then it
also needs `libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel`).

## Build (Debian / Ubuntu)

```sh
sudo apt install build-essential pkg-config libmpv-dev libcurl4-openssl-dev fonts-freefont-ttf \
                 libraylib-dev        # if your release has it; otherwise:
sudo apt install libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev   # for RAYLIB=local
make            # uses the system raylib through pkg-config if found, otherwise builds raylib 5.5 locally
```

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
--no-audio      decode with mpv but send the sound to a null sink (headless / tests)
--no-resume     do not resume the last stream
--width W --height H, --fullscreen
```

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
| 1 / W, 2 / Home, 3 / `/`, 4 / V | World map, Clock, Search, Visualiser (VIS again = next style) |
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
`worldmap`, `vis`, `screenshot file.png`, `stats`, `quit`.

## How the audio works

mpv decodes to signed 16-bit 44.1 kHz stereo PCM into a FIFO (`ao=pcm`); a reader thread fills a ring buffer
and raylib's audio stream (miniaudio: PipeWire / PulseAudio / ALSA) plays it, so the visualiser analyses
exactly what you hear (2048-point FFT, 64 log bands, the firmware's level / peak algorithm). If no sound device
opens, or with `--no-audio`, a null sink consumes the PCM at the real-time rate so streams still run.
Volume is applied by mpv (firmware scale 0..21).

## CPU

No busy loop: raylib's frame pacing is off and the loop sleeps; input is polled every 15 ms and a frame is drawn
only when something changed or the screen needs it (clock: once a second on the second; world map and lists:
once a minute; visualiser: 30 fps; dragging: 60 fps).
