CXX := g++
AR := ar

CXXFLAGS := -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Wno-missing-field-initializers -DUNICODE -D_UNICODE -Iinclude
LDFLAGS := -ld3d11 -ldxgi -ld3dcompiler -ldwrite -lole32 -luuid -luser32 -lgdi32

BUILD := build
LIB := $(BUILD)/liblattice.a
OBJS := $(BUILD)/lattice.o
HDRS := include/lattice/lattice.h include/lattice/svg.h

all: $(LIB)

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

$(BUILD)/lattice.o: src/lattice.cpp $(HDRS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all clean