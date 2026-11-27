CC ?= gcc
STD := -std=c99
WARN := -Wall -Wextra -Wpedantic -Wshadow
INC := -Iinclude -Isrc
LIBS := -lm

CFLAGS ?= -O3 $(STD) $(WARN) $(INC)
VENDOR_CFLAGS := -O3 $(STD) -w $(INC)
SAN_FLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD_DIR := build
TARGET := kmc
TEST_BIN := test_runner

APP_SRCS := src/main.c src/kmeans.c src/png_io.c src/tui.c
APP_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(APP_SRCS))
VENDOR_OBJS := $(BUILD_DIR)/lodepng.o $(BUILD_DIR)/stb_impl.o

.PHONY: all debug test clean

all: $(TARGET)

$(TARGET): $(APP_OBJS) $(VENDOR_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

debug: CFLAGS := $(SAN_FLAGS) $(STD) $(WARN) $(INC)
debug: $(TARGET)

test: $(BUILD_DIR)/lodepng.o
	$(CC) $(SAN_FLAGS) $(STD) $(WARN) $(INC) -o $(TEST_BIN) tests/test_kmeans.c src/kmeans.c src/png_io.c src/tui.c $(BUILD_DIR)/lodepng.o $(LIBS)
	./$(TEST_BIN)

$(BUILD_DIR)/%.o: src/%.c src/kmeans.h src/png_io.h src/tui.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/stb_impl.o: src/stb_impl.c include/stb_image.h | $(BUILD_DIR)
	$(CC) $(VENDOR_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/lodepng.o: include/lodepng.c include/lodepng.h | $(BUILD_DIR)
	$(CC) $(VENDOR_CFLAGS) -c -o $@ $<

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(TEST_BIN)
