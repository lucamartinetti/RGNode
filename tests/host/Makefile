# Host tests for the Reticulum stack (lib/microReticulum) and the firmware's
# portable parts. Use run.sh, which fetches the dependencies first.
ROOT  := ../..
DEPS  := .deps
BUILD := .build
CXX   ?= c++

DEFS := -DHAS_RNS -DRNS_USE_FS -DRNS_PERSIST_PATHS -DMSGPACK_USE_BOOST=OFF -DFIREWALL_MODE
# The cryptographic libraries (lib/microReticulum/src/Cryptography/Backend.h):
# libsodium and TF-PSA-Crypto (mbedTLS 4), from pkg-config unless given.
CRYPTO_CFLAGS ?= $(shell pkg-config --cflags libsodium tfpsacrypto)
CRYPTO_LIBS   ?= $(shell pkg-config --libs libsodium tfpsacrypto)
INC  := -I$(ROOT)/lib/microReticulum/src -I$(DEPS)/ArduinoJson/src \
        -I$(DEPS)/MsgPack -I$(DEPS)/ArxContainer -I$(DEPS)/ArxTypeTraits -I$(DEPS)/DebugLog -I. $(CRYPTO_CFLAGS)
SAN  := -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined
BASE := -std=gnu++17 -O1 -g $(SAN) $(DEFS) $(INC) -MMD -MP

RNS_SRC    := $(wildcard $(ROOT)/lib/microReticulum/src/*.cpp $(ROOT)/lib/microReticulum/src/*/*.cpp)
RNS_OBJ    := $(patsubst $(ROOT)/lib/microReticulum/src/%.cpp,$(BUILD)/rns/%.o,$(RNS_SRC))
# The library the stack used before (attermann/Crypto), for test_crypto_old
# alone: the new backend must give what it gave.
OLD_CRYPTO_SRC := $(wildcard $(DEPS)/Crypto/*.cpp)
OLD_CRYPTO_OBJ := $(patsubst $(DEPS)/Crypto/%.cpp,$(BUILD)/oldcrypto/%.o,$(OLD_CRYPTO_SRC))
TESTS      := $(patsubst %.cpp,$(BUILD)/%,$(wildcard test_*.cpp))

all: $(TESTS)

# The library and its dependencies are not ours to lint: no warnings there.
$(BUILD)/rns/%.o: $(ROOT)/lib/microReticulum/src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(BASE) -w -c $< -o $@

$(BUILD)/oldcrypto/%.o: $(DEPS)/Crypto/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(BASE) -I$(DEPS)/Crypto -w -c $< -o $@

$(BUILD)/test_crypto_old: test_crypto_old.cpp $(RNS_OBJ) $(OLD_CRYPTO_OBJ)
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -Wall -Wextra -Wno-unused-parameter -I$(DEPS)/Crypto $< $(RNS_OBJ) $(OLD_CRYPTO_OBJ) $(CRYPTO_LIBS) -o $@

$(BUILD)/test_%: test_%.cpp $(RNS_OBJ)
	@mkdir -p $(BUILD)
	$(CXX) $(BASE) -Wall -Wextra -Wno-unused-parameter $< $(RNS_OBJ) $(CRYPTO_LIBS) -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
