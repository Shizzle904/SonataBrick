# Invoked by docker-build.sh with CROSS_COMPILE, SYSROOT and DEPS set.
CC       = $(CROSS_COMPILE)gcc
CXX      = $(CROSS_COMPILE)g++
STRIP    = $(CROSS_COMPILE)strip
CFLAGS   = -O2 -Wall -Wno-unused-result -pthread -D_REENTRANT \
           -D_FORTIFY_SOURCE=2 -fstack-protector-strong -Werror=format-security \
           -ffunction-sections -fdata-sections -MMD -MP \
           -Isrc -I$(DEPS)/include -I$(SYSROOT)/usr/include/SDL2 $(EXTRA_CFLAGS)
CXXFLAGS = -O2 -Wall -Wno-unused-result -pthread -D_REENTRANT \
           -DNDEBUG -DR8B_PFFFT_DOUBLE=1 -fno-exceptions -fno-rtti \
           -ffunction-sections -fdata-sections -MMD -MP \
           -Isrc -I$(DEPS)/include -I$(DEPS)/include/r8brain $(EXTRA_CFLAGS)
LDFLAGS  = -L$(DEPS)/lib -Wl,--gc-sections -static-libstdc++ -static-libgcc
LIBS     = -lavformat -lavcodec -lswscale -lswresample -lavutil -lsoxr -lr8brain -lz \
           -lSDL2_ttf -lSDL2 -lm -lpthread -ldl

OBJ_DIR  = build/obj
C_SRCS   = $(sort $(wildcard src/*.c src/*/*.c))
CPP_SRCS = $(sort $(wildcard src/*.cpp src/*/*.cpp))
C_OBJS   = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(C_SRCS))
CPP_OBJS = $(patsubst src/%.cpp,$(OBJ_DIR)/%.o,$(CPP_SRCS))
OBJS     = $(C_OBJS) $(CPP_OBJS)
DEPS_F   = $(OBJS:.o=.d)

.PHONY: all clean test_oversample

all: vibe

HOST_CC   ?= gcc
HOST_CXX  ?= g++
HOST_DEPS ?= build/deps/host_install
OS_C_SRCS   = $(sort $(wildcard src/oversample/*.c))
OS_CPP_SRCS = $(sort $(wildcard src/oversample/*.cpp))

test_oversample: tests/test_oversample.c $(OS_C_SRCS) $(OS_CPP_SRCS)
	@mkdir -p $(OBJ_DIR)/host
	@for f in $(OS_CPP_SRCS); do \
	  $(HOST_CXX) -O2 -DNDEBUG -DR8B_PFFFT_DOUBLE=1 -fno-exceptions -fno-rtti -Wall -Wextra \
	    -Isrc -I$(HOST_DEPS)/include -I$(HOST_DEPS)/include/r8brain -c $$f -o $(OBJ_DIR)/host/$$(basename $$f .cpp).o || exit 1; \
	done
	$(HOST_CC) -std=c99 -O2 -Wall -Wextra -Isrc -I$(HOST_DEPS)/include \
	  tests/test_oversample.c $(OS_C_SRCS) $(OBJ_DIR)/host/*.o \
	  -L$(HOST_DEPS)/lib -lsoxr -lr8brain -lstdc++ -lm -lpthread -ldl -o $@

test_oversample_arm: tests/test_oversample.c $(OS_C_SRCS) $(OS_CPP_SRCS)
	@mkdir -p $(OBJ_DIR)/arm_test
	@for f in $(OS_CPP_SRCS); do \
	  $(CXX) $(CXXFLAGS) -c $$f -o $(OBJ_DIR)/arm_test/$$(basename $$f .cpp).o || exit 1; \
	done
	@for f in $(OS_C_SRCS); do \
	  $(CC) $(CFLAGS) -c $$f -o $(OBJ_DIR)/arm_test/$$(basename $$f .c).o || exit 1; \
	done
	$(CC) $(CFLAGS) -c tests/test_oversample.c -o $(OBJ_DIR)/arm_test/test_oversample.o
	$(CXX) $(OBJ_DIR)/arm_test/*.o -L$(DEPS)/lib -Wl,--gc-sections -static-libstdc++ -static-libgcc \
	  -lsoxr -lr8brain -lm -lpthread -ldl -o $@
	$(STRIP) $@

test_usb_dsd_arm: tests/test_usb_dsd.c src/oversample/os_usb_dsd.c src/oversample/os_usb_dsd.h
	$(CC) $(CFLAGS) tests/test_usb_dsd.c src/oversample/os_usb_dsd.c -lm -lpthread -o $@
	$(STRIP) $@

vibe: $(OBJS)
	$(CXX) $(OBJS) -o $@ $(LDFLAGS) $(LIBS)
	$(STRIP) $@

$(OBJ_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

-include $(DEPS_F)

clean:
	rm -rf vibe test_oversample $(OBJ_DIR)
