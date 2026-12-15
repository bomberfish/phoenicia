# Phoenicia — dev build (macOS/Linux)
# Builds the host layer for testing. The ARM .so is not loaded on x86/arm64 dev hosts.

CC = cc
CFLAGS = -Wall -Wextra -std=c99 -g -Isrc/bridge -Isrc/host -Isrc/renderer -Isrc/platform -Isrc/test -Isrc/borg -D_POSIX_C_SOURCE=200809L
LDFLAGS = -ldl -lpthread -lcurl

BRIDGE_SRC = \
	src/bridge/wire.c \
	src/bridge/bridge.c \
	src/bridge/bridge_jni.c \
	src/bridge/bridge_modules.c

HOST_SRC = \
	src/host/guest_runtime.c \
	src/host/guest_check.c \
	src/host/host_events.c \
	src/host/host_deviceinfo.c \
	src/host/host_orientation.c \
	src/host/host_storage.c \
	src/host/host_timing.c \
	src/host/host_networking.c \
	src/host/host_websocket.c \
	src/host/host_access.c \
	src/host/host_appstate.c \
	src/host/host_crypto.c \
	src/host/host_database.c \
	src/host/host_strings.c \
	src/host/host_uimanager.c \
	src/host/host_input_events.c \
	src/host/host_motion.c \
	src/host/host_media.c \
	src/host/host_stubs.c \
	src/host/host_main.c \
	src/host/experiment_rewrite.c

RENDERER_SRC = \
	src/renderer/view_tree.c \
	src/renderer/text_tui.c

PLATFORM_SRC = \
	src/platform/dev_websocket.c

TEST_SRC = \
	src/test/mock_guest.c

MAIN_SRC = src/main.c

ALL_SRC = $(BRIDGE_SRC) $(HOST_SRC) $(RENDERER_SRC) $(PLATFORM_SRC) $(TEST_SRC) $(MAIN_SRC)
OBJ = $(ALL_SRC:.c=.o)

TARGET = phoenicia

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) $(TARGET)
