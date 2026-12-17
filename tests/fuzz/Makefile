# Fuzz targets (libFuzzer, clang). Use run.sh, which fetches the host tests'
# dependencies and runs each target for a while.
ROOT  := ../..
DEPS  := ../host/.deps
BUILD := .build
CXX   := clang++

DEFS := -DHAS_RNS -DRNS_USE_FS -DRNS_PERSIST_PATHS -DFIREWALL_MODE
CRYPTO_CFLAGS ?= $(shell pkg-config --cflags libsodium tfpsacrypto)
CRYPTO_LIBS   ?= $(shell pkg-config --libs libsodium tfpsacrypto)
INC  := -I$(ROOT)/lib/microReticulum/src -I$(DEPS)/ArduinoJson/src -I../host $(CRYPTO_CFLAGS)
SAN  := -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined
BASE := -std=gnu++17 -O1 -g $(SAN) $(DEFS) $(INC) -MMD -MP

RNS_SRC    := $(wildcard $(ROOT)/lib/microReticulum/src/*.cpp $(ROOT)/lib/microReticulum/src/*/*.cpp)
RNS_OBJ    := $(patsubst $(ROOT)/lib/microReticulum/src/%.cpp,$(BUILD)/rns/%.o,$(RNS_SRC))
TARGETS    := $(patsubst %.cpp,$(BUILD)/%,$(wildcard fuzz_*.cpp))

all: $(TARGETS)

# Coverage for the library (the crypto libraries are linked as they are:
# their branches are not ours to explore and only slow the search).
$(BUILD)/rns/%.o: $(ROOT)/lib/microReticulum/src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(BASE) -fsanitize=fuzzer-no-link -w -c $< -o $@

$(BUILD)/fuzz_lxmf: fuzz_lxmf.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -fsanitize=fuzzer -Wall -Wextra $< -o $@

$(BUILD)/fuzz_metrics: fuzz_metrics.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -fsanitize=fuzzer -Wall -Wextra $< -o $@

$(BUILD)/fuzz_pack: fuzz_pack.cpp $(RNS_OBJ)
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -fsanitize=fuzzer -Wall -Wextra -Wno-unused-parameter $< $(RNS_OBJ) $(CRYPTO_LIBS) -o $@

$(BUILD)/fuzz_%: fuzz_%.cpp $(RNS_OBJ)
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -fsanitize=fuzzer -Wall -Wextra -Wno-unused-parameter $< $(RNS_OBJ) $(CRYPTO_LIBS) -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
