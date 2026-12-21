CC ?= cc
CPPFLAGS ?= -Ic/include
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
YAML_CFLAGS := $(shell pkg-config --cflags yaml-0.1 2>/dev/null)
YAML_LIBS := $(shell pkg-config --libs yaml-0.1 2>/dev/null)

CPPFLAGS += $(YAML_CFLAGS) -D_GNU_SOURCE
LDLIBS += $(YAML_LIBS)

BUILD_DIR := build
BINARY := $(BUILD_DIR)/driveranalyzer
SOURCES := $(wildcard c/src/*.c)
OBJECTS := $(patsubst c/src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))

.PHONY: all clean test

all: $(BINARY)

$(BINARY): $(OBJECTS)
	@mkdir -p $(@D)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

$(BUILD_DIR)/%.o: c/src/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

test: $(BINARY)
	$(BINARY) analyze demo --format json >/dev/null
	$(BINARY) analyze summary --instrument mockanalyze --format json >/dev/null

clean:
	rm -rf $(BUILD_DIR)
