#include "Backend.h"

bool RNS::Cryptography::backend_ready() {
	// 0: not tried, 1: ready, -1: failed.
	static int state = 0;
	if (state == 0) {
		const bool psa = psa_crypto_init() == PSA_SUCCESS;
		const bool sodium = sodium_init() >= 0;   // 1: already started
		state = (psa && sodium) ? 1 : -1;
	}
	return state == 1;
}
