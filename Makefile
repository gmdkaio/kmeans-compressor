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

APP_SRCS := src/main.c
APP_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(APP_SRCS))
VENDOR_OBJS := $(BUILD_DIR)/lodepng.o $(BUILD_DIR)/stb_impl.o

.PHONY: all debug clean

all: $(TARGET)

$(TARGET): $(APP_OBJS) $(VENDOR_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

debug: CFLAGS := $(SAN_FLAGS) $(STD) $(WARN) $(INC)
debug: $(TARGET)

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/stb_impl.o: src/stb_impl.c include/stb_image.h | $(BUILD_DIR)
	$(CC) $(VENDOR_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/lodepng.o: include/lodepng.c include/lodepng.h | $(BUILD_DIR)
	$(CC) $(VENDOR_CFLAGS) -c -o $@ $<

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR) $(TARGET)
