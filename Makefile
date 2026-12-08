# Radio clock, Linux desktop port (C11, raylib + libmpv + libcurl).
#
#   make            build ./radioclock (uses the system raylib via pkg-config if it has one,
#                   otherwise downloads raylib 5.5 into third_party/ and builds it statically)
#   make RAYLIB=local   force the vendored raylib even if pkg-config finds one
#   make run [DATA=data]    build and run against a data set (radiomap/ + radiodb/)
#   make install [PREFIX=~/.local] [DATA=/path/to/data]   binary, .desktop entry and icons (DATA is written
#                   into the installed user's config.ini as data_dir, so the app grid launcher finds the maps)
#   make uninstall [PREFIX=~/.local]
#   make clean / make distclean (distclean also drops third_party/)
#   make icons      (maintainers) re-render desktop/*.png and src/icon_png.h from desktop/radioclock.svg
#
# The Radio Map readers src/fw/rm_data.c / rm_parse.c / rm_history.c are vendored unchanged from the
# esp32RadioAlarmClock firmware, so the data-set formats are the same on the device and on the desktop.

CC      ?= cc
PKG     ?= pkg-config
RAYLIB_VER := 5.5
TP      := third_party
RLDIR   := $(TP)/raylib-$(RAYLIB_VER)/src
FW      := src/fw

UNAME_S := $(shell uname -s)

CFLAGS  ?= -O2 -g
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
           -Isrc -I$(FW)
ifneq ($(UNAME_S),Darwin)
override CFLAGS += -Wno-format-truncation
endif

HAVE_SYS_RAYLIB := $(shell $(PKG) --exists raylib 2>/dev/null && echo yes)
ifeq ($(RAYLIB),local)
HAVE_SYS_RAYLIB :=
endif

ifeq ($(HAVE_SYS_RAYLIB),yes)
RL_CFLAGS := $(shell $(PKG) --cflags raylib)
RL_LIBS   := $(shell $(PKG) --libs raylib)
RL_DEP    :=
else
RL_CFLAGS := -I$(RLDIR)
ifeq ($(UNAME_S),Darwin)
RL_LIBS   := $(RLDIR)/libraylib.a -framework CoreVideo -framework IOKit -framework Cocoa -framework GLUT -framework OpenGL
else
RL_LIBS   := $(RLDIR)/libraylib.a -lGL -lX11 -ldl -lrt
endif
RL_DEP    := $(RLDIR)/libraylib.a
endif

MPV_CFLAGS  := $(shell $(PKG) --cflags mpv)
MPV_LIBS    := $(shell $(PKG) --libs mpv)
ifeq ($(UNAME_S),Darwin)
CURL_CFLAGS :=
CURL_LIBS   := -lcurl
FT_CFLAGS   := $(shell $(PKG) --cflags freetype2)
FT_LIBS     := $(shell $(PKG) --libs freetype2) -framework CoreText -framework CoreFoundation
else
CURL_CFLAGS := $(shell $(PKG) --cflags libcurl)
CURL_LIBS   := $(shell $(PKG) --libs libcurl)
FT_CFLAGS   := $(shell $(PKG) --cflags freetype2 fontconfig)
FT_LIBS     := $(shell $(PKG) --libs freetype2 fontconfig)
endif

SRC := src/main.c src/plat.c src/gfx.c src/ui.c src/map.c src/vis.c src/audio.c src/sdb.c src/rm.c src/config.c \
       src/console.c src/net.c src/sentry.c
FWSRC := $(FW)/rm_data.c $(FW)/rm_parse.c $(FW)/rm_history.c
OBJ := $(patsubst src/%.c,obj/%.o,$(SRC)) $(patsubst $(FW)/%.c,obj/fw_%.o,$(FWSRC))

GIT_REV := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)

all: radioclock

radioclock: $(RL_DEP) $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(RL_LIBS) $(MPV_LIBS) $(CURL_LIBS) $(FT_LIBS) -lm -lpthread

obj/%.o: src/%.c src/rc.h src/plat.h src/icon_png.h $(RL_DEP) | obj
	$(CC) $(CFLAGS) $(RL_CFLAGS) $(MPV_CFLAGS) $(CURL_CFLAGS) $(FT_CFLAGS) -DGIT_REV=\"$(GIT_REV)\" -c $< -o $@

obj/fw_%.o: $(FW)/%.c | obj
	$(CC) $(CFLAGS) -c $< -o $@

obj:
	mkdir -p obj

# Vendored raylib (only when the system has none): fetched once, built as a static library.
$(RLDIR)/libraylib.a:
	mkdir -p $(TP)
	test -f $(TP)/raylib-$(RAYLIB_VER).tar.gz || \
	  curl -fsSL -o $(TP)/raylib-$(RAYLIB_VER).tar.gz \
	  https://github.com/raysan5/raylib/archive/refs/tags/$(RAYLIB_VER).tar.gz
	tar -C $(TP) -xzf $(TP)/raylib-$(RAYLIB_VER).tar.gz
	$(MAKE) -C $(RLDIR) PLATFORM=PLATFORM_DESKTOP RAYLIB_LIBTYPE=STATIC

PREFIX  ?= $(HOME)/.local
BINDIR  := $(PREFIX)/bin
APPDIR  := $(PREFIX)/share/applications
ICONDIR := $(PREFIX)/share/icons/hicolor
CFGDIR  := $(if $(XDG_CONFIG_HOME),$(XDG_CONFIG_HOME),$(HOME)/.config)/radioclock

install: radioclock
	install -Dm755 radioclock $(DESTDIR)$(BINDIR)/radioclock
	install -Dm644 desktop/radioclock.desktop $(DESTDIR)$(APPDIR)/radioclock.desktop
	sed -i 's|^Exec=.*|Exec=$(BINDIR)/radioclock|' $(DESTDIR)$(APPDIR)/radioclock.desktop
	install -Dm644 desktop/radioclock.svg $(DESTDIR)$(ICONDIR)/scalable/apps/radioclock.svg
	for s in 48 128 256; do install -Dm644 desktop/radioclock-$$s.png $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/radioclock.png; done
	@if [ -n "$(DATA)" ]; then \
	  d=$$(realpath "$(DATA)"); test -d "$$d/radiomap" || { echo "DATA=$$d has no radiomap/ folder"; exit 1; }; \
	  mkdir -p "$(CFGDIR)"; touch "$(CFGDIR)/config.ini"; \
	  sed -i '/^data_dir=/d' "$(CFGDIR)/config.ini"; echo "data_dir=$$d" >> "$(CFGDIR)/config.ini"; \
	  echo "data_dir=$$d written to $(CFGDIR)/config.ini"; fi
	-command -v update-desktop-database >/dev/null && update-desktop-database -q $(DESTDIR)$(APPDIR)
	-command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t -f $(DESTDIR)$(ICONDIR)
	@echo "installed to $(PREFIX) (make sure $(BINDIR) is on PATH for a terminal launch)"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/radioclock $(DESTDIR)$(APPDIR)/radioclock.desktop
	rm -f $(DESTDIR)$(ICONDIR)/scalable/apps/radioclock.svg
	for s in 48 128 256; do rm -f $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/radioclock.png; done
	-command -v update-desktop-database >/dev/null && update-desktop-database -q $(DESTDIR)$(APPDIR)
	-command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t -f $(DESTDIR)$(ICONDIR)
	@echo "settings in $(CFGDIR) were left alone"

icons:
	for s in 48 128 256; do rsvg-convert -w $$s -h $$s desktop/radioclock.svg -o desktop/radioclock-$$s.png; done
	python3 -c "d=open('desktop/radioclock-128.png','rb').read(); \
	  rows=['    '+', '.join('0x%02x'%b for b in d[i:i+20])+',' for i in range(0,len(d),20)]; \
	  open('src/icon_png.h','w').write('// Generated from desktop/radioclock-128.png by \x60make icons\x60 (window icon, embedded so the binary needs no files).\n' \
	  + 'static const unsigned char kIconPng[%d] = {\n' % len(d) + '\n'.join(rows) + '\n};\n')"

DATA ?=
run: radioclock
	./radioclock $(if $(DATA),--data $(DATA))

clean:
	rm -rf obj radioclock

distclean: clean
	rm -rf $(TP)

.PHONY: all run clean distclean install uninstall icons
