CC ?= cc
CPPFLAGS ?= -Iinclude
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
YAML_CFLAGS := $(shell pkg-config --cflags yaml-0.1 2>/dev/null)
YAML_LIBS := $(shell pkg-config --libs yaml-0.1 2>/dev/null)

CPPFLAGS += $(YAML_CFLAGS) -D_GNU_SOURCE
LDLIBS += $(YAML_LIBS)

BUILD_DIR := build
BINARY := $(BUILD_DIR)/driveranalyzer
TEST_BINARY := $(BUILD_DIR)/test_kernelscope
SOURCES := $(wildcard src/*.c)
OBJECTS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))
LIB_OBJECTS := $(filter-out $(BUILD_DIR)/main.o,$(OBJECTS))
TEST_SOURCES := $(wildcard tests/*.c)
TEST_OBJECTS := $(patsubst tests/%.c,$(BUILD_DIR)/tests/%.o,$(TEST_SOURCES))

.PHONY: all clean test

all: $(BINARY)

$(BINARY): $(OBJECTS)
	@mkdir -p $(@D)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/tests/%.o: tests/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) -Isrc $(CFLAGS) -c $< -o $@

$(TEST_BINARY): $(TEST_OBJECTS) $(LIB_OBJECTS)
	@mkdir -p $(@D)
	$(CC) $(LDFLAGS) -o $@ $(TEST_OBJECTS) $(LIB_OBJECTS) $(LDLIBS)

test: $(BINARY) $(TEST_BINARY)
	$(TEST_BINARY) tests/fixtures/bundle tests/fixtures/incomplete examples/analyze.yaml
	sh tests/cli_test.sh $(BINARY) tests/fixtures/bundle tests/fixtures/incomplete examples/analyze.yaml
	$(BINARY) analyze demo --format json >/dev/null
	$(BINARY) analyze summary --instrument mockanalyze --format json >/dev/null

clean:
	rm -rf $(BUILD_DIR)
