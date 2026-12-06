#pragma once

// AnnounceRate: decides when the node stops passing on the announces of a
// destination that announces too often. Written from RETICULUM_BEHAVIOUR.md
// §13, "Announce rate limiting"; the numbers are explained there.
//
// It knows nothing about packets: Key is any copyable type with ==, so the
// table also builds and runs on a host (tests/native/test_announce_rate.cpp).
// Times are seconds on one clock, passed in by the caller. The board builds
// this as C++11.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace RNS {

template <typename Key>
class AnnounceRate {
public:
	static constexpr double   DEFAULT_TARGET_S  = 3600;  // wanted seconds between two announces
	static constexpr uint16_t DEFAULT_GRACE     = 5;     // announces too soon before blocking starts
	static constexpr double   DEFAULT_PENALTY_S = 0;     // added to a block
	static constexpr double   MIN_RETAIN_S      = 3600;  // a quiet entry is kept at least this long

	struct Entry {
		Key key;
		double last;           // the last announce that was passed on
		double blocked_until;  // 0: not blocked
		uint16_t violations;   // announces too soon, less those on time
	};

	AnnounceRate(double target_s = DEFAULT_TARGET_S, uint16_t grace = DEFAULT_GRACE,
	             double penalty_s = DEFAULT_PENALTY_S, size_t capacity = 512)
		: _target(target_s), _grace(grace), _penalty(penalty_s), _capacity(capacity) {}

	// An announce for key arrives at now, one the node would pass on.
	// Returns true when the node must not pass it on.
	bool blocked(const Key& key, double now) {
		_now = now;
		Entry* entry = find(key);
		if (!entry) {
			make_room(now);
			if (_capacity == 0) { return false; }
			Entry fresh = {key, now, 0, 0};
			_entries.push_back(fresh);
			return false;
		}
		if (now <= entry->blocked_until) { return true; }
		if (now - entry->last < _target) {
			if (entry->violations < UINT16_MAX) { entry->violations++; }
		}
		else if (entry->violations > 0) {
			entry->violations--;
		}
		if (entry->violations > _grace) {
			entry->blocked_until = entry->last + _target + _penalty;
			return true;
		}
		entry->last = now;
		return false;
	}

	// Forgets entries nothing needs any more: quiet for longer than the
	// retention time, and not blocked. Returns how many went.
	size_t cull(double now) {
		_now = now;
		size_t before = _entries.size();
		size_t kept = 0;
		for (size_t i = 0; i < _entries.size(); i++) {
			if (!expired(_entries[i], now)) {
				if (kept != i) { _entries[kept] = _entries[i]; }
				kept++;
			}
		}
		_entries.resize(kept);
		return before - kept;
	}

	void clear() { _entries.clear(); }
	size_t size() const { return _entries.size(); }
	size_t capacity() const { return _capacity; }
	void capacity(size_t capacity) {
		_capacity = capacity;
		while (_entries.size() > _capacity) { evict_one(); }
	}
	double target() const { return _target; }
	uint16_t grace() const { return _grace; }
	double penalty() const { return _penalty; }
	double retain() const {
		double floor_s = MIN_RETAIN_S;  // a copy: C++11 would need a definition to bind the member
		return _target > floor_s ? _target : floor_s;
	}
	const std::vector<Entry>& entries() const { return _entries; }

	const Entry* entry(const Key& key) const {
		for (size_t i = 0; i < _entries.size(); i++) {
			if (_entries[i].key == key) { return &_entries[i]; }
		}
		return nullptr;
	}

private:
	Entry* find(const Key& key) {
		for (size_t i = 0; i < _entries.size(); i++) {
			if (_entries[i].key == key) { return &_entries[i]; }
		}
		return nullptr;
	}

	bool expired(const Entry& entry, double now) const {
		return now > entry.blocked_until && now - entry.last > retain();
	}

	// Room for one more: expired entries go first; if none, the entry
	// longest unheard that is not blocked, or failing that the one
	// longest unheard.
	void make_room(double now) {
		if (_entries.size() < _capacity) { return; }
		cull(now);
		while (_capacity > 0 && _entries.size() >= _capacity) { evict_one(); }
	}

	void evict_one() {
		if (_entries.empty()) { return; }
		size_t victim = 0;
		for (size_t i = 1; i < _entries.size(); i++) {
			if (goes_before(_entries[i], _entries[victim])) { victim = i; }
		}
		_entries[victim] = _entries.back();
		_entries.pop_back();
	}

	// Whether a should go before b: one not blocked goes first, then the
	// one longest unheard.
	bool goes_before(const Entry& a, const Entry& b) const {
		bool a_blocked = _now <= a.blocked_until;
		bool b_blocked = _now <= b.blocked_until;
		if (a_blocked != b_blocked) { return !a_blocked; }
		return a.last < b.last;
	}

	double _target;
	uint16_t _grace;
	double _penalty;
	size_t _capacity;
	double _now = 0;  // the latest time passed in
	std::vector<Entry> _entries;
};

}  // namespace RNS
