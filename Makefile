# Invoked by docker-build.sh with CROSS_COMPILE, SYSROOT and DEPS set.
CC      = $(CROSS_COMPILE)gcc
STRIP   = $(CROSS_COMPILE)strip
CFLAGS  = -O2 -Wall -Wno-unused-result -pthread -D_REENTRANT \
          -D_FORTIFY_SOURCE=2 -fstack-protector-strong -Werror=format-security \
          -I$(DEPS)/include -I$(SYSROOT)/usr/include/SDL2 $(EXTRA_CFLAGS)
LDFLAGS = -L$(DEPS)/lib
LIBS    = -lavformat -lavcodec -lswscale -lswresample -lavutil -lz \
          -lSDL2_ttf -lSDL2 -lm -lpthread

SRCS = src/main.c src/engine.c src/library.c src/browse.c src/dl.c \
       src/platform.c src/usbaudio_link.c src/lyrics.c src/cJSON.c
HDRS = src/engine.h src/library.h src/browse.h src/dl.h \
       src/platform.h src/usbaudio_link.h src/lyrics.h src/cJSON.h src/i18n.h

vibe: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(SRCS) -o $@ $(LDFLAGS) $(LIBS)
	$(STRIP) $@

clean:
	rm -f vibe
