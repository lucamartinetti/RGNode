#pragma once

// NetStamp: the proof-of-work stamps Reticulum 1.6 puts on announces and path
// requests. Written from RTNode's RETICULUM_BEHAVIOUR.md §8, "Network
// stamps"; the formats and the numbers are explained there.
//
// It knows nothing about packets, interfaces or Arduino, and never touches
// the heap: everything works on byte arrays the caller owns. So it also
// builds and runs on a host (tests/native/test_net_stamp.cpp).
//
// It carries its own SHA-256 block function rather than using the Crypto
// library's class: the search hashes one 64-byte block per candidate from a
// saved state, and the host tests build without any library.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace RNS { namespace NetStamp {

// ─── Formats (the wire format; every node reads these) ──────────────────────
static const size_t  HASH_LENGTH         = 16;   // a destination hash, transport id or tag
static const size_t  STAMP_LENGTH        = 14;
static const uint8_t EXT_MARKER          = 0xC1; // first byte of a stamp extension
static const uint8_t EXT_FLAGS_NONE      = 0x00;
static const uint8_t PR_FLAGS_UNSTAMPED  = 0xFF; // passed on by a node that stamps, for one that doesn't
static const size_t  PR_EXT_LENGTH       = 2 + STAMP_LENGTH;      // marker, flags, stamp
static const size_t  ANNOUNCE_EXT_LENGTH = 2 + STAMP_LENGTH + 2;  // marker, flags, stamp, link cost
static const size_t  PR_LEGACY_LENGTH    = 2 * HASH_LENGTH;       // destination, tag
static const size_t  PR_LENGTH           = 3 * HASH_LENGTH;       // destination, transport id, tag
static const size_t  PR_STAMPED_LENGTH   = PR_LENGTH + PR_EXT_LENGTH;
static const size_t  PR_MATERIAL_LENGTH  = 2 * HASH_LENGTH;       // destination, tag
static const size_t  PUBLIC_KEY_LENGTH   = 64;
static const size_t  NAME_HASH_LENGTH    = 10;
static const size_t  DESTINATION_MATERIAL_LENGTH = HASH_LENGTH + PUBLIC_KEY_LENGTH + NAME_HASH_LENGTH;

// ─── Costs ──────────────────────────────────────────────────────────────────
// A cost, or the value of a stamp, is a count of 1/256ths: 15.8 is 4045.
typedef uint16_t Cost;
static const Cost COST_ONE = 256;
static const Cost COST_CAP = 100 * COST_ONE;  // no cost is higher

// The nearest 1/256th to a cost written as a decimal, within 0 and the cap.
constexpr Cost cost(double decimal) {
	return decimal <= 0 ? (Cost)0
	     : decimal >= 100 ? COST_CAP
	     : (Cost)(decimal * COST_ONE + 0.5);
}

// What Reticulum 1.6.1 nodes use unless configured otherwise.
static const Cost PR_VALUE          = cost(15.8);  // made for a path request
static const Cost PR_COST           = cost(15.8);  // required of a path request
static const Cost DESTINATION_VALUE = cost(25.0);  // made for an announce
static const Cost DESTINATION_COST  = cost(23.5);  // required of an announce

// ─── SHA-256 ────────────────────────────────────────────────────────────────
namespace Sha256 {

inline const uint32_t* round_constants() {
	static const uint32_t K[64] = {
		0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
		0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
		0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
		0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
		0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
		0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
		0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
		0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2,
	};
	return K;
}

inline void start(uint32_t state[8]) {
	static const uint32_t INITIAL[8] = {
		0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
	};
	memcpy(state, INITIAL, sizeof(INITIAL));
}

inline uint32_t rotr(uint32_t x, uint8_t n) { return (x >> n) | (x << (32 - n)); }

// Hashes one 64-byte block into state.
inline void block(uint32_t state[8], const uint8_t* data) {
	const uint32_t* K = round_constants();
	uint32_t w[64];
	for (int i = 0; i < 16; i++) {
		w[i] = ((uint32_t)data[4 * i] << 24) | ((uint32_t)data[4 * i + 1] << 16)
		     | ((uint32_t)data[4 * i + 2] << 8) | (uint32_t)data[4 * i + 3];
	}
	for (int i = 16; i < 64; i++) {
		uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
	for (int i = 0; i < 64; i++) {
		uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
		uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	state[0] += a; state[1] += b; state[2] += c; state[3] += d;
	state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

// Writes the padding that follows `filled` bytes at the end of a message of
// `total` bytes. The caller checks that it fits: filled + 9 <= 64.
inline void pad(uint8_t* last_block, size_t filled, uint64_t total) {
	last_block[filled] = 0x80;
	memset(last_block + filled + 1, 0, 64 - filled - 1);
	uint64_t bits = total * 8;
	for (int i = 0; i < 8; i++) { last_block[63 - i] = (uint8_t)(bits >> (8 * i)); }
}

// SHA-256 of first followed by second, into hash (32 bytes).
inline void of(const uint8_t* first, size_t first_length, const uint8_t* second, size_t second_length, uint8_t* hash) {
	uint32_t state[8];
	uint8_t buffer[64];
	size_t filled = 0;
	start(state);
	const uint8_t* parts[2] = { first, second };
	const size_t lengths[2] = { first_length, second_length };
	for (int part = 0; part < 2; part++) {
		const uint8_t* from = parts[part];
		size_t left = lengths[part];
		while (left > 0) {
			size_t take = (left < 64 - filled) ? left : 64 - filled;
			memcpy(buffer + filled, from, take);
			filled += take; from += take; left -= take;
			if (filled == 64) { block(state, buffer); filled = 0; }
		}
	}
	if (filled + 9 > 64) {
		buffer[filled] = 0x80;
		memset(buffer + filled + 1, 0, 64 - filled - 1);
		block(state, buffer);
		memset(buffer, 0, 64);
		uint64_t bits = (uint64_t)(first_length + second_length) * 8;
		for (int i = 0; i < 8; i++) { buffer[63 - i] = (uint8_t)(bits >> (8 * i)); }
	}
	else {
		pad(buffer, filled, first_length + second_length);
	}
	block(state, buffer);
	for (int i = 0; i < 8; i++) {
		hash[4 * i]     = (uint8_t)(state[i] >> 24);
		hash[4 * i + 1] = (uint8_t)(state[i] >> 16);
		hash[4 * i + 2] = (uint8_t)(state[i] >> 8);
		hash[4 * i + 3] = (uint8_t)(state[i]);
	}
}

}  // namespace Sha256

// ─── Targets and values ─────────────────────────────────────────────────────

// MANTISSAS[f] = floor(2^33 * 2^(f/256)): where the 256 steps between one
// whole cost and the next fall. Every node uses these exact numbers.
inline const uint64_t* mantissas() {
	static const uint64_t MANTISSAS[256] = {
		0x200000000ULL, 0x201635F4BULL, 0x202C7B53FULL, 0x2042D0287ULL,
		0x2059347CEULL, 0x206FA85C2ULL, 0x20862BD0DULL, 0x209CBEE5EULL,
		0x20B361A62ULL, 0x20CA141C7ULL, 0x20E0D653BULL, 0x20F7A856EULL,
		0x210E8A30EULL, 0x21257BECCULL, 0x213C7D958ULL, 0x21538F363ULL,
		0x216AB0D9FULL, 0x2181E28BCULL, 0x21992456EULL, 0x21B076467ULL,
		0x21C7D865AULL, 0x21DF4ABFBULL, 0x21F6CD5FFULL, 0x220E6051AULL,
		0x222603A02ULL, 0x223DB756BULL, 0x22557B80DULL, 0x226D5029EULL,
		0x2285355D5ULL, 0x229D2B269ULL, 0x22B531914ULL, 0x22CD48A8EULL,
		0x22E57078FULL, 0x22FDA90D2ULL, 0x2315F2711ULL, 0x232E4CB06ULL,
		0x2346B7D6DULL, 0x235F33F02ULL, 0x2377C1080ULL, 0x23905F2A5ULL,
		0x23A90E62DULL, 0x23C1CEBD6ULL, 0x23DAA045FULL, 0x23F383087ULL,
		0x240C7710CULL, 0x24257C6AFULL, 0x243E9322FULL, 0x2457BB44FULL,
		0x2470F4DCEULL, 0x248A3FF70ULL, 0x24A39C9F6ULL, 0x24BD0AE23ULL,
		0x24D68ACBCULL, 0x24F01C683ULL, 0x2509BFC3EULL, 0x252374EB2ULL,
		0x253D3BEA3ULL, 0x255714CDAULL, 0x2570FFA1BULL, 0x258AFC72EULL,
		0x25A50B4DCULL, 0x25BF2C3ECULL, 0x25D95F527ULL, 0x25F3A4957ULL,
		0x260DFC146ULL, 0x262865DBDULL, 0x2642E1F89ULL, 0x265D70775ULL,
		0x26781164CULL, 0x2692C4CDCULL, 0x26AD8ABF2ULL, 0x26C86345BULL,
		0x26E34E6E7ULL, 0x26FE4C463ULL, 0x27195CDA0ULL, 0x27348036EULL,
		0x274FB669CULL, 0x276AFF7FDULL, 0x27865B862ULL, 0x27A1CA89DULL,
		0x27BD4C982ULL, 0x27D8E1BE3ULL, 0x27F48A095ULL, 0x28104586CULL,
		0x282C1443EULL, 0x2847F64E1ULL, 0x2863EBB2AULL, 0x287FF47F0ULL,
		0x289C10C0CULL, 0x28B840854ULL, 0x28D483DA3ULL, 0x28F0DACD1ULL,
		0x290D456B8ULL, 0x2929C3C32ULL, 0x294655E1AULL, 0x2962FBD4DULL,
		0x297FB5AA6ULL, 0x299C83702ULL, 0x29B96533FULL, 0x29D65B03BULL,
		0x29F364ED3ULL, 0x2A1082FE8ULL, 0x2A2DB5459ULL, 0x2A4AFBD07ULL,
		0x2A6856AD3ULL, 0x2A85C5E9EULL, 0x2AA34994BULL, 0x2AC0E1BBDULL,
		0x2ADE8E6D6ULL, 0x2AFC4FB7CULL, 0x2B1A25A92ULL, 0x2B38104FFULL,
		0x2B560FBA9ULL, 0x2B7423F75ULL, 0x2B924D14BULL, 0x2BB08B213ULL,
		0x2BCEDE2B5ULL, 0x2BED4641BULL, 0x2C0BC372EULL, 0x2C2A55CD9ULL,
		0x2C48FD607ULL, 0x2C67BA3A3ULL, 0x2C868C699ULL, 0x2CA573FD7ULL,
		0x2CC47104AULL, 0x2CE3838E1ULL, 0x2D02ABA89ULL, 0x2D21E9633ULL,
		0x2D413CCCFULL, 0x2D60A5F4EULL, 0x2D8024EA1ULL, 0x2D9FB9BBAULL,
		0x2DBF6478CULL, 0x2DDF2530BULL, 0x2DFEFBF2AULL, 0x2E1EE8CDEULL,
		0x2E3EEBD1DULL, 0x2E5F050DDULL, 0x2E7F34914ULL, 0x2E9F7A6BAULL,
		0x2EBFD6AC8ULL, 0x2EE049635ULL, 0x2F00D29FBULL, 0x2F2172715ULL,
		0x2F4228E7DULL, 0x2F62F612EULL, 0x2F83DA026ULL, 0x2FA4D4C5FULL,
		0x2FC5E66D9ULL, 0x2FE70F092ULL, 0x30084EA87ULL, 0x3029A55BAULL,
		0x304B13329ULL, 0x306C983D7ULL, 0x308E348C4ULL, 0x30AFE82F3ULL,
		0x30D1B3368ULL, 0x30F395B26ULL, 0x31158FB31ULL, 0x3137A148FULL,
		0x3159CA845ULL, 0x317C0B75AULL, 0x319E642D6ULL, 0x31C0D4BC1ULL,
		0x31E35D322ULL, 0x3205FDA05ULL, 0x3228B6172ULL, 0x324B86A75ULL,
		0x326E6F619ULL, 0x32917056BULL, 0x32B489979ULL, 0x32D7BB34EULL,
		0x32FB053FBULL, 0x331E67C8FULL, 0x3341E2E19ULL, 0x3365769AAULL,
		0x338923054ULL, 0x33ACE8329ULL, 0x33D0C633CULL, 0x33F4BD1A0ULL,
		0x3418CCF6BULL, 0x343CF5DB1ULL, 0x346137D89ULL, 0x348593008ULL,
		0x34AA07647ULL, 0x34CE9515EULL, 0x34F33C266ULL, 0x3517FCA78ULL,
		0x353CD6AAFULL, 0x3561CA426ULL, 0x3586D77FAULL, 0x35ABFE747ULL,
		0x35D13F32BULL, 0x35F699CC4ULL, 0x361C0E531ULL, 0x36419CD93ULL,
		0x366745709ULL, 0x368D082B6ULL, 0x36B2E51BCULL, 0x36D8DC53EULL,
		0x36FEEDE5FULL, 0x372519E44ULL, 0x374B60614ULL, 0x3771C16F3ULL,
		0x37983D209ULL, 0x37BED387EULL, 0x37E584B7AULL, 0x380C50C28ULL,
		0x383337BB0ULL, 0x385A39B3FULL, 0x388156BFFULL, 0x38A88EF1FULL,
		0x38CFE25CAULL, 0x38F751131ULL, 0x391EDB280ULL, 0x394680AEAULL,
		0x396E41B9DULL, 0x39961E5CDULL, 0x39BE16AABULL, 0x39E62AB6BULL,
		0x3A0E5A940ULL, 0x3A36A6561ULL, 0x3A5F0E101ULL, 0x3A8791D59ULL,
		0x3AB031B9FULL, 0x3AD8EDD0CULL, 0x3B01C62D9ULL, 0x3B2ABAE3FULL,
		0x3B53CC07BULL, 0x3B7CF9AC7ULL, 0x3BA643E60ULL, 0x3BCFAAC83ULL,
		0x3BF92E66FULL, 0x3C22CED63ULL, 0x3C4C8C29EULL, 0x3C7666762ULL,
		0x3CA05DCF1ULL, 0x3CCA7248CULL, 0x3CF4A3F78ULL, 0x3D1EF2EF9ULL,
		0x3D495F454ULL, 0x3D73E90CFULL, 0x3D9E905B1ULL, 0x3DC955443ULL,
		0x3DF437DCCULL, 0x3E1F38396ULL, 0x3E4A566EDULL, 0x3E759291BULL,
		0x3EA0ECB6DULL, 0x3ECC64F31ULL, 0x3EF7FB5B3ULL, 0x3F23B0044ULL,
		0x3F4F83033ULL, 0x3F7B746D2ULL, 0x3FA784571ULL, 0x3FD3B2D65ULL,
	};
	return MANTISSAS;
}

// The largest hash, as eight big-endian words, that a stamp of this cost may
// give: 2^(256 - cost), rounded down onto the mantissas.
inline void target_for(Cost cost, uint32_t target[8]) {
	if (cost > COST_CAP) { cost = COST_CAP; }
	if (cost == 0) {
		// 2^256: every hash passes.
		for (int i = 0; i < 8; i++) { target[i] = 0xFFFFFFFF; }
		return;
	}
	// 256 - cost, in 1/256ths, is `whole` and `fraction`/256.
	uint32_t room = 256u * COST_ONE - cost;
	int whole = (int)(room / COST_ONE);
	uint64_t mantissa = mantissas()[room % COST_ONE];
	// The target is mantissa * 2^(whole - 33): the mantissa's 34 bits, the
	// lowest of them at bit `whole - 33` of the 256.
	int lowest = whole - 33;
	for (int i = 0; i < 8; i++) { target[i] = 0; }
	for (int bit = 0; bit < 34; bit++) {
		int at = lowest + bit;
		if (((mantissa >> bit) & 1) && at >= 0 && at < 256) {
			target[7 - at / 32] |= (uint32_t)1 << (at % 32);
		}
	}
}

inline bool within_target(const uint32_t hash[8], const uint32_t target[8]) {
	for (int i = 0; i < 8; i++) {
		if (hash[i] < target[i]) { return true; }
		if (hash[i] > target[i]) { return false; }
	}
	return true;
}

inline void words_from(const uint8_t* hash, uint32_t words[8]) {
	for (int i = 0; i < 8; i++) {
		words[i] = ((uint32_t)hash[4 * i] << 24) | ((uint32_t)hash[4 * i + 1] << 16)
		         | ((uint32_t)hash[4 * i + 2] << 8) | (uint32_t)hash[4 * i + 3];
	}
}

// True when a hash (32 bytes) is one a stamp of this cost may give.
inline bool hash_meets(const uint8_t* hash, Cost cost) {
	uint32_t words[8], target[8];
	words_from(hash, words);
	target_for(cost, target);
	return within_target(words, target);
}

// True when stamp, appended to material, meets cost.
inline bool valid(const uint8_t* material, size_t material_length, const uint8_t* stamp, size_t stamp_length, Cost cost) {
	uint8_t hash[32];
	Sha256::of(material, material_length, stamp, stamp_length, hash);
	return hash_meets(hash, cost);
}

// The value of a hash (32 bytes), in 1/256ths: the highest cost it meets, or
// 1/256th less for a hash that is exactly a target. 256 times 256 for a hash
// of all zeros, so this does not fit a Cost.
inline uint32_t value_of_hash(const uint8_t* hash) {
	int zeros = 0;
	while (zeros < 256 && !(hash[zeros / 8] & (0x80 >> (zeros % 8)))) { zeros++; }
	if (zeros == 256) { return 256u * COST_ONE; }
	// The hash's leading 1 and the 33 bits after it (zeros past the end),
	// to set against the mantissas.
	uint64_t leading = 0;
	for (int bit = zeros; bit < zeros + 34; bit++) {
		leading <<= 1;
		if (bit < 256 && (hash[bit / 8] & (0x80 >> (bit % 8)))) { leading |= 1; }
	}
	// Each mantissa at or below it is 1/256th off the next whole value.
	const uint64_t* steps = mantissas();
	uint32_t at_or_below = 0;
	while (at_or_below < 256 && steps[at_or_below] <= leading) { at_or_below++; }
	return ((uint32_t)(zeros + 1) * COST_ONE) - at_or_below;
}

// The value of a stamp: the highest cost it meets for this material.
inline uint32_t value_of(const uint8_t* material, size_t material_length, const uint8_t* stamp, size_t stamp_length) {
	uint8_t hash[32];
	Sha256::of(material, material_length, stamp, stamp_length, hash);
	return value_of_hash(hash);
}

// ─── Search ─────────────────────────────────────────────────────────────────

// Looks for a stamp a few candidates at a time, so a caller with other work
// can come back to it. The material's whole 64-byte blocks are hashed once;
// every candidate then costs one block.
class Search {
public:
	// Starts looking for a stamp over material at cost, from seed
	// (STAMP_LENGTH random bytes). False when the stamp and the padding do
	// not fit the material's last block (a length that leaves more than 41
	// bytes over): no stamp Reticulum uses does that.
	bool begin(const uint8_t* material, size_t length, Cost cost, const uint8_t* seed) {
		_running = false;
		_found = false;
		_tried = 0;
		size_t over = length % 64;
		if (over + STAMP_LENGTH + 9 > 64) { return false; }
		Sha256::start(_state);
		for (size_t done = 0; done + 64 <= length; done += 64) { Sha256::block(_state, material + done); }
		memcpy(_last, material + (length - over), over);
		memcpy(_last + over, seed, STAMP_LENGTH);
		Sha256::pad(_last, over + STAMP_LENGTH, length + STAMP_LENGTH);
		_at = (uint8_t)over;
		target_for(cost, _target);
		_running = true;
		return true;
	}

	// Tries up to `candidates` more. True once a stamp is found.
	bool run(uint32_t candidates) {
		if (_found) { return true; }
		if (!_running) { return false; }
		uint8_t* stamp = _last + _at;
		while (candidates-- > 0) {
			// Count up through the stamp's first 8 bytes.
			for (int i = 0; i < 8 && ++stamp[i] == 0; i++) {}
			uint32_t hash[8];
			memcpy(hash, _state, sizeof(hash));
			Sha256::block(hash, _last);
			_tried++;
			if (within_target(hash, _target)) {
				_found = true;
				_running = false;
				return true;
			}
		}
		return false;
	}

	void stop() { _running = false; _found = false; }
	bool running() const { return _running; }
	bool found() const { return _found; }
	uint64_t tried() const { return _tried; }
	// The stamp found (STAMP_LENGTH bytes); meaningful once found().
	const uint8_t* stamp() const { return _last + _at; }

private:
	uint32_t _state[8];    // SHA-256 after the material's whole blocks
	uint32_t _target[8];
	uint8_t  _last[64];    // the rest of the material, the candidate, the padding
	uint8_t  _at = 0;      // where the candidate starts in _last
	bool     _running = false;
	bool     _found = false;
	uint64_t _tried = 0;
};

// ─── Path requests ──────────────────────────────────────────────────────────

// The parts of a path request's data. Pointers into the data; null when the
// request does not carry that part.
struct PathRequest {
	const uint8_t* destination  = nullptr;  // HASH_LENGTH
	const uint8_t* transport_id = nullptr;  // HASH_LENGTH
	const uint8_t* tag          = nullptr;  // HASH_LENGTH
	const uint8_t* ext          = nullptr;  // PR_EXT_LENGTH: marker, flags, stamp
};

// False for any length but the three path requests have.
inline bool parse_path_request(const uint8_t* data, size_t length, PathRequest& request) {
	request = PathRequest();
	if (length == PR_STAMPED_LENGTH) {
		request.transport_id = data + HASH_LENGTH;
		request.tag = data + 2 * HASH_LENGTH;
		request.ext = data + 3 * HASH_LENGTH;
	}
	else if (length == PR_LENGTH) {
		request.transport_id = data + HASH_LENGTH;
		request.tag = data + 2 * HASH_LENGTH;
	}
	else if (length == PR_LEGACY_LENGTH) {
		request.tag = data + HASH_LENGTH;
	}
	else {
		return false;
	}
	request.destination = data;
	return true;
}

// True when a path request's extension holds a stamp, as far as its first two
// bytes say: false for none, for one that marks the request as unstamped, and
// for one that does not start with the marker.
inline bool pr_ext_has_stamp(const uint8_t* ext) {
	return ext && ext[0] == EXT_MARKER && ext[1] != PR_FLAGS_UNSTAMPED;
}

// True for no extension, and for one that marks the request as unstamped:
// the two a node may put its own stamp on. An extension it cannot read is
// neither stamped nor unstamped, and is passed on as it is.
inline bool pr_is_unstamped(const uint8_t* ext) {
	return !ext || (ext[0] == EXT_MARKER && ext[1] == PR_FLAGS_UNSTAMPED);
}

// What a path request's stamp is made over: destination hash, tag.
inline void pr_material(uint8_t* material, const uint8_t* destination, const uint8_t* tag) {
	memcpy(material, destination, HASH_LENGTH);
	memcpy(material + HASH_LENGTH, tag, HASH_LENGTH);
}

// A path request's extension (PR_EXT_LENGTH bytes) around a stamp.
inline void write_pr_ext(uint8_t* ext, const uint8_t* stamp) {
	ext[0] = EXT_MARKER;
	ext[1] = EXT_FLAGS_NONE;
	memcpy(ext + 2, stamp, STAMP_LENGTH);
}

// True when the extension's stamp meets cost for this destination and tag.
inline bool pr_stamp_valid(const uint8_t* destination, const uint8_t* tag, const uint8_t* ext, Cost cost) {
	if (!ext || ext[0] != EXT_MARKER) { return false; }
	uint8_t material[PR_MATERIAL_LENGTH];
	pr_material(material, destination, tag);
	return valid(material, sizeof(material), ext + 2, STAMP_LENGTH, cost);
}

// ─── Announces ──────────────────────────────────────────────────────────────

// What an announce's stamp is made over: destination hash, public key, name
// hash. It is the same for every announce of a destination.
inline void destination_material(uint8_t* material, const uint8_t* destination, const uint8_t* public_key, const uint8_t* name_hash) {
	memcpy(material, destination, HASH_LENGTH);
	memcpy(material + HASH_LENGTH, public_key, PUBLIC_KEY_LENGTH);
	memcpy(material + HASH_LENGTH + PUBLIC_KEY_LENGTH, name_hash, NAME_HASH_LENGTH);
}

// The extension (ANNOUNCE_EXT_LENGTH bytes) that ends a stamped announce's
// app data. link_cost is what the destination asks of a link request: its
// 1/256ths, then its whole part.
inline void write_announce_ext(uint8_t* ext, const uint8_t* stamp, Cost link_cost) {
	if (link_cost > COST_CAP) { link_cost = COST_CAP; }
	ext[0] = EXT_MARKER;
	ext[1] = EXT_FLAGS_NONE;
	memcpy(ext + 2, stamp, STAMP_LENGTH);
	ext[2 + STAMP_LENGTH]     = (uint8_t)(link_cost % COST_ONE);
	ext[2 + STAMP_LENGTH + 1] = (uint8_t)(link_cost / COST_ONE);
}

// Finds the extension at the end of an announce's app data. False when there
// is none this node can read: too short, no marker, the last byte's top bit
// set (kept for a later format), or a link cost above the cap.
inline bool find_announce_ext(const uint8_t* app_data, size_t length, const uint8_t*& stamp, Cost& link_cost) {
	if (!app_data || length < ANNOUNCE_EXT_LENGTH) { return false; }
	const uint8_t* ext = app_data + (length - ANNOUNCE_EXT_LENGTH);
	uint8_t last = ext[ANNOUNCE_EXT_LENGTH - 1];
	if (ext[0] != EXT_MARKER || (last & 0x80)) { return false; }
	uint32_t cost = (uint32_t)(last & 0x7F) * COST_ONE + ext[ANNOUNCE_EXT_LENGTH - 2];
	if (cost > COST_CAP) { return false; }
	stamp = ext + 2;
	link_cost = (Cost)cost;
	return true;
}

// True when an announce carries a stamp that meets cost. data is the announce
// packet's data: public key, name hash, 10-byte random hash, a 32-byte ratchet
// when the packet's context flag is set, 64-byte signature, app data.
inline bool announce_stamp_valid(const uint8_t* destination, const uint8_t* data, size_t length, bool has_ratchet, Cost cost) {
	const size_t app_data_at = PUBLIC_KEY_LENGTH + NAME_HASH_LENGTH + 10 + (has_ratchet ? 32 : 0) + 64;
	if (!data || length < app_data_at) { return false; }
	const uint8_t* stamp = nullptr;
	Cost link_cost = 0;
	if (!find_announce_ext(data + app_data_at, length - app_data_at, stamp, link_cost)) { return false; }
	uint8_t material[DESTINATION_MATERIAL_LENGTH];
	destination_material(material, destination, data, data + PUBLIC_KEY_LENGTH);
	return valid(material, sizeof(material), stamp, STAMP_LENGTH, cost);
}

} }  // namespace RNS::NetStamp
