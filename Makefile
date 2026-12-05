# Radio clock, Linux desktop port (C11, raylib + libmpv + libcurl).
#
#   make            build ./radioclock (uses the system raylib via pkg-config if it has one,
#                   otherwise downloads raylib 5.5 into third_party/ and builds it statically)
#   make RAYLIB=local   force the vendored raylib even if pkg-config finds one
#   make run DATA=/path/to/sdcard     build and run against a data set (radiomap/ + radiodb/)
#   make clean / make distclean (distclean also drops third_party/)
#
# The Radio Map readers rm_data.c / rm_parse.c / rm_history.c are shared with the firmware: they are
# compiled straight from ../src (unchanged) so the SD formats can never drift between the two builds.

CC      ?= cc
PKG     ?= pkg-config
RAYLIB_VER := 5.5
TP      := third_party
RLDIR   := $(TP)/raylib-$(RAYLIB_VER)/src
FW      := ../src

CFLAGS  ?= -O2 -g
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-format-truncation \
           -Isrc -I$(FW)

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
RL_LIBS   := $(RLDIR)/libraylib.a -lGL -lX11 -ldl -lrt
RL_DEP    := $(RLDIR)/libraylib.a
endif

MPV_CFLAGS  := $(shell $(PKG) --cflags mpv)
MPV_LIBS    := $(shell $(PKG) --libs mpv)
CURL_CFLAGS := $(shell $(PKG) --cflags libcurl)
CURL_LIBS   := $(shell $(PKG) --libs libcurl)

SRC := src/main.c src/gfx.c src/ui.c src/map.c src/vis.c src/audio.c src/sdb.c src/rm.c src/config.c \
       src/console.c src/net.c
FWSRC := $(FW)/rm_data.c $(FW)/rm_parse.c $(FW)/rm_history.c
OBJ := $(patsubst src/%.c,obj/%.o,$(SRC)) $(patsubst $(FW)/%.c,obj/fw_%.o,$(FWSRC))

GIT_REV := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)

all: radioclock

radioclock: $(RL_DEP) $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(RL_LIBS) $(MPV_LIBS) $(CURL_LIBS) -lm -lpthread

obj/%.o: src/%.c src/rc.h $(RL_DEP) | obj
	$(CC) $(CFLAGS) $(RL_CFLAGS) $(MPV_CFLAGS) $(CURL_CFLAGS) -DGIT_REV=\"$(GIT_REV)\" -c $< -o $@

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

run: radioclock
	./radioclock --data $(DATA)

clean:
	rm -rf obj radioclock

distclean: clean
	rm -rf $(TP)

.PHONY: all run clean distclean
