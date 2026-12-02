# Invoked by docker-build.sh with CROSS_COMPILE, SYSROOT and DEPS set.
CC      = $(CROSS_COMPILE)gcc
STRIP   = $(CROSS_COMPILE)strip
CFLAGS  = -O2 -Wall -Wno-unused-result -pthread -D_REENTRANT \
          -D_FORTIFY_SOURCE=2 -fstack-protector-strong -Werror=format-security \
          -ffunction-sections -fdata-sections -MMD -MP \
          -Isrc -I$(DEPS)/include -I$(SYSROOT)/usr/include/SDL2 $(EXTRA_CFLAGS)
LDFLAGS = -L$(DEPS)/lib -Wl,--gc-sections
LIBS    = -lavformat -lavcodec -lswscale -lswresample -lavutil -lz \
          -lSDL2_ttf -lSDL2 -lm -lpthread

OBJ_DIR = build/obj
SRCS    = $(sort $(wildcard src/*.c src/*/*.c))
OBJS    = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SRCS))
DEPS_F  = $(OBJS:.o=.d)

.PHONY: all clean

all: vibe

vibe: $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS) $(LIBS)
	$(STRIP) $@

$(OBJ_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

-include $(DEPS_F)

clean:
	rm -rf vibe $(OBJ_DIR)
