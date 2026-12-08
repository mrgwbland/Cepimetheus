VERSION ?= dev
CC ?= gcc
THREAD_FLAGS ?= -pthread -fopenmp
CFLAGS ?= -Ofast -march=native -flto=auto -MMD -MP -Wall -Wextra -Wpedantic -Iinclude -I$(BUILD_DIR) $(THREAD_FLAGS) -DENGINE_VERSION=\"$(VERSION)\" -g -fno-omit-frame-pointer #(last two for profiling)
RELEASE_FLAGS ?= -Ofast -flto=auto -MMD -MP -Iinclude -I$(BUILD_DIR) $(THREAD_FLAGS) -DENGINE_VERSION=\"$(VERSION)\"
WIN_CC ?= x86_64-w64-mingw32-gcc
WIN32_CC ?= i686-w64-mingw32-gcc
BUILD_DIR ?= release

EXE := $(BUILD_DIR)/Cepimetheus
NET_FILE := nets/cepi0.bin
NET_HEADER := $(BUILD_DIR)/net.h

SRC := \
    src/main.c \
    src/uci.c \
    src/eval.c \
    src/search.c \
    src/search_helpers.c \
    src/tt.c \
    src/movepicker.c \
    src/think.c \
    src/thread.c \
    src/movegen.c \
    src/move.c \
    src/board.c \
    src/bitboard.c \
    src/zobrist.c \
    src/see.c

OBJ := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRC))

.PHONY: all clean run windows release spsa

all: $(EXE)

spsa: CFLAGS += -DSPSA_TUNING
spsa: clean $(EXE)


$(BUILD_DIR)/eval.o: $(NET_HEADER)

$(NET_HEADER): $(NET_FILE)
	mkdir -p $(BUILD_DIR)
	python3 -c 'import pathlib; d=pathlib.Path("$(NET_FILE)").read_bytes(); pathlib.Path("$(NET_HEADER)").write_text("static const uint8_t raw_net_data[] = {" + ",".join(map(str, d)) + "};\n")'

$(BUILD_DIR)/%.o: src/%.c
	mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(EXE): $(OBJ)
	$(CC) $(CFLAGS) $^ -o $@ -lm

-include $(OBJ:.o=.d)

run: $(EXE)
	./$(EXE)

windows:
	$(MAKE) clean
	$(MAKE) CC=$(WIN_CC) EXE=$(BUILD_DIR)/Cepimetheus.exe THREAD_FLAGS='-pthread -static -static-libgcc'

release: $(NET_HEADER)
	mkdir -p $(BUILD_DIR)
	$(CC) $(RELEASE_FLAGS) -march=x86-64 $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-64 -lm
	$(WIN_CC) $(RELEASE_FLAGS) -march=x86-64 -static -static-libgcc $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-64.exe -lm
	$(CC) $(RELEASE_FLAGS) -march=x86-64-v2 $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-POPCNT -lm
	$(WIN_CC) $(RELEASE_FLAGS) -march=x86-64-v2 -static -static-libgcc $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-POPCNT.exe -lm
	$(CC) $(RELEASE_FLAGS) -march=x86-64-v3 -DNO_PEXT $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-AVX2 -lm
	$(WIN_CC) $(RELEASE_FLAGS) -march=x86-64-v3 -DNO_PEXT -static -static-libgcc $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-AVX2.exe -lm
	$(CC) $(RELEASE_FLAGS) -march=x86-64-v3 -DUSE_PEXT $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-BMI2 -lm
	$(WIN_CC) $(RELEASE_FLAGS) -march=x86-64-v3 -DUSE_PEXT -static -static-libgcc $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-BMI2.exe -lm
	$(CC) $(RELEASE_FLAGS) -march=x86-64-v4 -DUSE_PEXT $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-AVX512 -lm
	$(WIN_CC) $(RELEASE_FLAGS) -march=x86-64-v4 -DUSE_PEXT -static -static-libgcc $(SRC) -o $(BUILD_DIR)/Cepimetheus-$(VERSION)-AVX512.exe -lm

clean:
	rm -rf $(BUILD_DIR)
