CC ?= gcc
STD := -std=c99
WARN := -Wall -Wextra -Wpedantic -Wshadow
INC := -Iinclude -Isrc
LIBS := -lm

CFLAGS ?= -O3 $(STD) $(WARN) $(INC)
VENDOR_CFLAGS := -O3 $(STD) -w $(INC)
SAN_FLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD_DIR := build
DEBUG_DIR := build/debug
TARGET := kmc
DEBUG_BIN := $(DEBUG_DIR)/kmc
TEST_BIN := test_runner

APP_SRCS := src/main.c src/kmeans.c src/png_io.c src/tui.c src/viz.c
APP_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(APP_SRCS))
DEBUG_OBJS := $(patsubst src/%.c,$(DEBUG_DIR)/%.o,$(APP_SRCS))
VENDOR_OBJS := $(BUILD_DIR)/lodepng.o $(BUILD_DIR)/stb_impl.o

.PHONY: all debug test clean

all: $(TARGET)

$(TARGET): $(APP_OBJS) $(VENDOR_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

debug: $(DEBUG_BIN)

$(DEBUG_BIN): $(DEBUG_OBJS) $(VENDOR_OBJS)
	$(CC) $(SAN_FLAGS) $(STD) $(WARN) $(INC) -o $@ $^ $(LIBS)

test: $(BUILD_DIR)/lodepng.o
	$(CC) $(SAN_FLAGS) $(STD) $(WARN) $(INC) -o $(TEST_BIN) tests/test_kmeans.c src/kmeans.c src/png_io.c src/tui.c src/viz.c $(BUILD_DIR)/lodepng.o $(LIBS)
	./$(TEST_BIN)

$(BUILD_DIR)/%.o: src/%.c src/kmeans.h src/png_io.h src/tui.h src/viz.h src/font_jbmono.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(DEBUG_DIR)/%.o: src/%.c src/kmeans.h src/png_io.h src/tui.h src/viz.h src/font_jbmono.h | $(DEBUG_DIR)
	$(CC) $(SAN_FLAGS) $(STD) $(WARN) $(INC) -c -o $@ $<

$(BUILD_DIR)/stb_impl.o: src/stb_impl.c include/stb_image.h | $(BUILD_DIR)
	$(CC) $(VENDOR_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/lodepng.o: include/lodepng.c include/lodepng.h | $(BUILD_DIR)
	$(CC) $(VENDOR_CFLAGS) -c -o $@ $<

$(BUILD_DIR) $(DEBUG_DIR):
	mkdir -p $@

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(TEST_BIN)
