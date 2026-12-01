# Fuzz targets (libFuzzer, clang). Use run.sh, which fetches the host tests'
# dependencies and runs each target for a while.
ROOT  := ../..
DEPS  := ../host/.deps
BUILD := .build
CXX   := clang++

DEFS := -DHAS_RNS -DRNS_USE_FS -DRNS_PERSIST_PATHS -DMSGPACK_USE_BOOST=OFF -DFIREWALL_MODE
INC  := -I$(ROOT)/lib/microReticulum/src -I$(DEPS)/Crypto -I$(DEPS)/ArduinoJson/src \
        -I$(DEPS)/MsgPack -I$(DEPS)/ArxContainer -I$(DEPS)/ArxTypeTraits -I$(DEPS)/DebugLog -I../host
SAN  := -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined
BASE := -std=gnu++17 -O1 -g $(SAN) $(DEFS) $(INC) -MMD -MP

RNS_SRC    := $(wildcard $(ROOT)/lib/microReticulum/src/*.cpp $(ROOT)/lib/microReticulum/src/*/*.cpp)
CRYPTO_SRC := $(wildcard $(DEPS)/Crypto/*.cpp)
RNS_OBJ    := $(patsubst $(ROOT)/lib/microReticulum/src/%.cpp,$(BUILD)/rns/%.o,$(RNS_SRC))
CRYPTO_OBJ := $(patsubst $(DEPS)/Crypto/%.cpp,$(BUILD)/crypto/%.o,$(CRYPTO_SRC))
TARGETS    := $(patsubst %.cpp,$(BUILD)/%,$(wildcard fuzz_*.cpp))

all: $(TARGETS)

# Coverage for the library, not for the crypto (its branches are not ours to
# explore and only slow the search).
$(BUILD)/rns/%.o: $(ROOT)/lib/microReticulum/src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(BASE) -fsanitize=fuzzer-no-link -w -c $< -o $@

$(BUILD)/crypto/%.o: $(DEPS)/Crypto/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(BASE) -w -c $< -o $@

$(BUILD)/fuzz_lxmf: fuzz_lxmf.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -fsanitize=fuzzer -Wall -Wextra $< -o $@

$(BUILD)/fuzz_%: fuzz_%.cpp $(RNS_OBJ) $(CRYPTO_OBJ)
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -fsanitize=fuzzer -Wall -Wextra -Wno-unused-parameter $< $(RNS_OBJ) $(CRYPTO_OBJ) -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
