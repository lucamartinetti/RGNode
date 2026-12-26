// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RTNode (https://github.com/jrl290/RTNode-HeltecV4), then for
// RGNode (https://github.com/lucamartinetti/RGNode); the changes are in
// RGNode's git history, which includes RTNode's.

#include "Transport.h"
#include "Utilities/Pack.h"
#include "Link.h"

#include "Reticulum.h"
#include "Destination.h"
#include "Identity.h"
#include "Packet.h"
#include "Interface.h"
#include "Log.h"
#include "Cryptography/Random.h"
#include "Cryptography/HKDF.h"
#include "Utilities/OS.h"
#include "Utilities/Persistence.h"

#include <algorithm>
#include <unistd.h>
#include <time.h>

using namespace RNS;
using namespace RNS::Type::Transport;
using namespace RNS::Utilities;

// ── Flat-map helpers (vector<pair<Bytes,T>> replaces std::map<Bytes,T>) ────
// Eliminates per-element tree-node allocation. Linear search is fine
// for N ≤ ~1000 on ESP32.

template <typename T>
static typename std::vector<std::pair<Bytes, T>>::iterator
flatmap_find(std::vector<std::pair<Bytes, T>>& vec, const Bytes& key) {
	for (auto it = vec.begin(); it != vec.end(); ++it) {
		if (it->first == key) return it;
	}
	return vec.end();
}

template <typename T>
static typename std::vector<std::pair<Bytes, T>>::const_iterator
flatmap_find(const std::vector<std::pair<Bytes, T>>& vec, const Bytes& key) {
	for (auto it = vec.begin(); it != vec.end(); ++it) {
		if (it->first == key) return it;
	}
	return vec.end();
}

template <typename T>
static void flatmap_upsert(std::vector<std::pair<Bytes, T>>& vec, const Bytes& key, const T& value) {
	auto it = flatmap_find(vec, key);
	if (it != vec.end()) {
		it->second = value;
	} else {
		vec.push_back({key, value});
	}
}

template <typename T>
static bool flatmap_erase(std::vector<std::pair<Bytes, T>>& vec, const Bytes& key) {
	auto it = flatmap_find(vec, key);
	if (it != vec.end()) {
		vec.erase(it);
		return true;
	}
	return false;
}

// ── Flat-set helpers (vector<Bytes> replaces std::set<Bytes>) ──────────────

static bool flatset_contains(const std::vector<Bytes>& vec, const Bytes& key) {
	return std::find(vec.begin(), vec.end(), key) != vec.end();
}

static void flatset_insert(std::vector<Bytes>& vec, const Bytes& key) {
	if (!flatset_contains(vec, key)) {
		vec.push_back(key);
	}
}

#if defined(INTERFACES_SET)
///*static*/ std::set<std::reference_wrapper<const Interface>, std::less<const Interface>> Transport::_interfaces;
/*static*/ std::set<std::reference_wrapper<Interface>, std::less<Interface>> Transport::_interfaces;
#elif defined(INTERFACES_LIST)
/*static*/ std::list<std::reference_wrapper<Interface>> Transport::_interfaces;
#elif defined(INTERFACES_MAP)
/*static*/ std::map<Bytes, Interface&> Transport::_interfaces;
#endif
#if defined(DESTINATIONS_SET)
/*static*/ std::set<Destination> Transport::_destinations;
#elif defined(DESTINATIONS_MAP)
/*static*/ std::map<Bytes, Destination> Transport::_destinations;
#endif
/*static*/ std::set<Link> Transport::_pending_links;
/*static*/ std::set<Link> Transport::_active_links;
/*static*/ std::vector<Bytes> Transport::_packet_hashlist;
/*static*/ std::vector<Bytes> Transport::_global_blobs;
/*static*/ std::list<PacketReceipt> Transport::_receipts;

/*static*/ std::map<Bytes, Transport::AnnounceEntry> Transport::_announce_table;
/*static*/ std::map<Bytes, std::deque<Transport::PathEntry>> Transport::_destination_table;
/*static*/ std::vector<Transport::CachedAnnounce> Transport::_announce_cache;
/*static*/ std::vector<std::pair<Bytes, Transport::ReverseEntry>> Transport::_reverse_table;
/*static*/ std::map<Bytes, Transport::LinkEntry> Transport::_link_table;
/*static*/ std::map<Bytes, Transport::AnnounceHistory> Transport::_announce_history;
/*static*/ std::map<Bytes, Transport::AnnounceEntry> Transport::_held_announces;
/*static*/ std::set<HAnnounceHandler> Transport::_announce_handlers;
/*static*/ std::map<Bytes, Transport::TunnelEntry> Transport::_tunnels;
// Announce rate limiting (RETICULUM_BEHAVIOUR.md §13). A target of 0 turns
// it off.
#ifndef RNS_ANNOUNCE_RATE_TARGET
#define RNS_ANNOUNCE_RATE_TARGET 3600
#endif
#ifndef RNS_ANNOUNCE_RATE_GRACE
#define RNS_ANNOUNCE_RATE_GRACE 5
#endif
#ifndef RNS_ANNOUNCE_RATE_PENALTY
#define RNS_ANNOUNCE_RATE_PENALTY 0
#endif
/*static*/ Transport::RateTable Transport::_announce_rate_table(RNS_ANNOUNCE_RATE_TARGET, RNS_ANNOUNCE_RATE_GRACE, RNS_ANNOUNCE_RATE_PENALTY, 0);
/*static*/ uint32_t Transport::_announces_rate_blocked = 0;
/*static*/ double Transport::_announce_rate_culled = 0;
/*static*/ std::vector<std::pair<Bytes, double>> Transport::_path_requests;
/*static*/ std::vector<std::pair<Bytes, Transport::DoubtedPath>> Transport::_doubted_paths;
/*static*/ std::vector<std::pair<Bytes, Transport::TriedPath>> Transport::_tried_paths;

/*static*/ std::vector<std::pair<Bytes, Transport::PathRequestEntry>> Transport::_discovery_path_requests;
/*static*/ std::set<Bytes> Transport::_discovery_pr_tags;
/*static*/ std::set<Bytes> Transport::_discovery_pr_tags_prev;

/*static*/ std::set<Destination> Transport::_control_destinations;
/*static*/ std::set<Bytes> Transport::_control_hashes;
/*static*/ std::map<Bytes, Bytes> Transport::_pending_local_path_requests;

// Network stamps (RETICULUM_BEHAVIOUR.md §8). A build can turn stamping of
// path requests or of announces off, or change the value they are stamped to.
#ifndef RNS_STAMP_PATH_REQUESTS
#define RNS_STAMP_PATH_REQUESTS 1
#endif
#ifndef RNS_PATH_REQUEST_STAMP_VALUE
#define RNS_PATH_REQUEST_STAMP_VALUE 15.8
#endif
#ifndef RNS_STAMP_ANNOUNCES
#define RNS_STAMP_ANNOUNCES 1
#endif
#ifndef RNS_ANNOUNCE_STAMP_VALUE
#define RNS_ANNOUNCE_STAMP_VALUE 25.0
#endif
// On, as Reticulum 1.6.2 has it: the node drops the path requests and
// announces of every device that does not stamp them, and sends none of its
// own without a stamp. 0 keeps the ways of Reticulum 1.6.1, where nodes did
// not require stamps yet.
#ifndef RNS_REQUIRE_STAMPS
#define RNS_REQUIRE_STAMPS 1
#endif
#ifndef RNS_PATH_REQUEST_COST
#define RNS_PATH_REQUEST_COST 15.8
#endif
#ifndef RNS_ANNOUNCE_COST
#define RNS_ANNOUNCE_COST 23.5
#endif
// What the destinations this node announces ask of a link request: nothing.
// None of them checks a link request's stamp.
static const NetStamp::Cost ANNOUNCED_LINK_COST = 0;
// The search for a stamp gets up to this long in each loop() pass, as the one
// in Advertise.h does.
static const uint64_t STAMP_SLICE_MS = 2;
// Candidates tried between two looks at the clock.
static const uint32_t STAMP_CANDIDATES_PER_LOOK = 16;
/*static*/ Transport::PathRequestStampJob Transport::_path_request_stamp_jobs[Transport::PATH_REQUEST_STAMP_JOBS];
/*static*/ uint8_t Transport::_path_request_stamp_job_count = 0;
/*static*/ NetStamp::Search Transport::_path_request_stamp_search;
/*static*/ bool Transport::_stamp_path_requests = (RNS_STAMP_PATH_REQUESTS != 0);
/*static*/ NetStamp::Cost Transport::_path_request_stamp_value = NetStamp::cost(RNS_PATH_REQUEST_STAMP_VALUE);
/*static*/ Transport::AnnounceStamp Transport::_announce_stamps[Transport::ANNOUNCE_STAMPS];
/*static*/ uint8_t Transport::_announce_stamp_count = 0;
/*static*/ NetStamp::Search Transport::_announce_stamp_search;
/*static*/ int8_t Transport::_announce_stamp_searching = -1;
/*static*/ double Transport::_announce_stamp_search_started = 0;
/*static*/ bool Transport::_stamp_announces = (RNS_STAMP_ANNOUNCES != 0);
/*static*/ NetStamp::Cost Transport::_announce_stamp_value = NetStamp::cost(RNS_ANNOUNCE_STAMP_VALUE);
/*static*/ Transport::load_stamp Transport::_load_stamp = nullptr;
/*static*/ Transport::save_stamp Transport::_save_stamp = nullptr;
/*static*/ bool Transport::_require_stamps = (RNS_REQUIRE_STAMPS != 0);
/*static*/ std::vector<Transport::DeferredAnnounce> Transport::_deferred_announces;
/*static*/ NetStamp::Cost Transport::_path_request_cost = NetStamp::cost(RNS_PATH_REQUEST_COST);
/*static*/ NetStamp::Cost Transport::_announce_cost = NetStamp::cost(RNS_ANNOUNCE_COST);
/*static*/ uint32_t Transport::_unstamped_dropped = 0;

/*static*/ double Transport::_start_time				= 0.0;
/*static*/ bool Transport::_jobs_locked					= false;
/*static*/ bool Transport::_jobs_running				= false;
/*static*/ float Transport::_job_interval				= 0.250;
/*static*/ double Transport::_jobs_last_run				= 0.0;
/*static*/ double Transport::_links_last_checked		= 0.0;
/*static*/ float Transport::_links_check_interval		= 1.0;
/*static*/ double Transport::_receipts_last_checked		= 0.0;
/*static*/ float Transport::_receipts_check_interval	= 1.0;
/*static*/ double Transport::_announces_last_checked	= 0.0;
/*static*/ float Transport::_announces_check_interval	= 1.0;
/*static*/ double Transport::_tables_last_culled		= 0.0;
// CBA MCU
/*static*/ //float Transport::_tables_cull_interval		= 5.0;
/*static*/ float Transport::_tables_cull_interval		= 60.0;
/*static*/ bool Transport::_saving_path_table			= false;
// CBA ACCUMULATES
// CBA MCU
/*static*/ //uint16_t Transport::_hashlist_maxsize		= 1000000;
/*static*/ //uint16_t Transport::_hashlist_maxsize		= 100;
/*static*/ uint16_t Transport::_hashlist_maxsize		= 100;
// CBA ACCUMULATES
// CBA MCU
/*static*/ //uint16_t Transport::_max_pr_tags			= 32000;
/*static*/ uint16_t Transport::_max_pr_tags				= 32;

// CBA
// CBA ACCUMULATES
/*static*/ uint16_t Transport::_path_table_maxsize		= 100;
// CBA ACCUMULATES
/*static*/ uint16_t Transport::_path_table_maxpersist	= 100;
/*static*/ uint8_t Transport::_path_table_max_hops		= PATHFINDER_M;
/*static*/ bool Transport::_sending_far				= false;
/*static*/ bool Transport::_outbound_far				= false;

// A frame the node sends for others is far when both its ends are more than
// one hop away (RETICULUM_BEHAVIOUR.md §11): neither end is a LoRa neighbour,
// a Bluetooth or LAN client, or a node on the backbone. A distance of 0 is
// not known, and is taken as near.
static inline bool far_ends(uint8_t a, uint8_t b) { return a > 1 && b > 1; }
/*static*/ uint32_t Transport::_far_announces_refused	= 0;
/*static*/ std::string Transport::_implementation_name = "RGNode";
/*static*/ std::string Transport::_implementation_version = "0";
/*static*/ uint32_t Transport::_tunnel_synthesis_rejected = 0;
/*static*/ Bytes Transport::_tunnel_synthesize_hash;
// Announce type filter (RETICULUM_BEHAVIOUR.md §15). Off unless a build sets
// these: types are a comma-separated list of full names or <name hashes>.
#ifndef RNS_ANNOUNCE_TYPES_IGNORED
#define RNS_ANNOUNCE_TYPES_IGNORED ""
#endif
#ifndef RNS_ANNOUNCE_TYPES_ALLOWED
#define RNS_ANNOUNCE_TYPES_ALLOWED ""
#endif
#ifndef RNS_ANNOUNCE_TYPES_REQUIRED_ONLY
#define RNS_ANNOUNCE_TYPES_REQUIRED_ONLY 0
#endif
/*static*/ std::vector<Bytes> Transport::_ignored_types;
/*static*/ std::vector<Bytes> Transport::_allowed_types;
/*static*/ bool Transport::_required_types_only = (RNS_ANNOUNCE_TYPES_REQUIRED_ONLY != 0);
/*static*/ uint32_t Transport::_announces_type_filtered = 0;

// The name hash of a type: a full name, or <20 hex digits>. Empty for
// neither.
static Bytes destination_type_hash(const std::string& type) {
	const size_t length = Type::Identity::NAME_HASH_LENGTH/8;
	std::string text = type;
	while (!text.empty() && text.front() == ' ') text.erase(text.begin());
	while (!text.empty() && text.back() == ' ') text.pop_back();
	if (text.empty()) return Bytes();
	if (text.front() == '<') {
		if (text.size() != 2 * length + 2 || text.back() != '>') return Bytes();
		Bytes hash;
		for (size_t i = 1; i + 1 < text.size(); i += 2) {
			int value = 0;
			for (size_t j = i; j < i + 2; j++) {
				char c = text[j];
				int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
				if (digit < 0) return Bytes();
				value = value * 16 + digit;
			}
			hash.append((uint8_t)value);
		}
		return hash;
	}
	return Identity::full_hash(Bytes((const uint8_t*)text.data(), text.size())).left(length);
}

static void add_type(std::vector<Bytes>& list, const Bytes& hash) {
	if (std::find(list.begin(), list.end(), hash) == list.end()) list.push_back(hash);
}

/*static*/ bool Transport::ignore_destination_type(const std::string& type) {
	Bytes hash = destination_type_hash(type);
	if (!hash) return false;
	add_type(_ignored_types, hash);
	return true;
}

/*static*/ bool Transport::allow_destination_type(const std::string& type) {
	Bytes hash = destination_type_hash(type);
	if (!hash) return false;
	add_type(_allowed_types, hash);
	return true;
}

/*static*/ void Transport::required_types_only(bool only) {
	_required_types_only = only;
	// The node's telemetry and updates need their requesters' announces.
	if (only) allow_destination_type("lxmf.delivery");
}

/*static*/ void Transport::clear_destination_types() {
	_ignored_types.clear();
	_allowed_types.clear();
}

// Each type in a comma-separated list, to add.
static void each_type(const char* list, bool (*add)(const std::string&)) {
	std::string all(list), one;
	for (size_t i = 0; i <= all.size(); i++) {
		if (i == all.size() || all[i] == ',') {
			if (!one.empty() && !add(one)) WARNING("Announce type filter: cannot read \"" + one + "\"");
			one.clear();
		}
		else one += all[i];
	}
}
/*static*/ double Transport::_last_saved				= 0.0;
/*static*/ float Transport::_save_interval				= 3600.0;
/*static*/ uint32_t Transport::_destination_table_crc	= 0;

/*static*/ Reticulum Transport::_owner({Type::NONE});

// FIREWALL MODE Whitelist 1: addresses of local devices (from LoRa and LocalTCP interfaces)
static std::vector<Bytes> _firewall_local_addresses;
// FIREWALL MODE Whitelist 2: addresses mentioned in packets from local devices
static std::vector<Bytes> _firewall_mentioned_addresses;
static const uint16_t _firewall_maxsize = 200;
// Backbone packets dropped for naming no address on either list, since boot.
static uint32_t _firewall_blocked = 0;

// ── Whitelist helpers: enforce uniqueness on push (no per-node alloc) ──
// The lists are culled from the front when over _firewall_maxsize, so every
// hit moves an address to the back: what is still in use is never what goes.
// (Oldest-added-first let 200 new LAN mentions evict the id of a link still
// carrying traffic, and its WAN side was blocked from then on.)
static bool wl_touch(std::vector<Bytes>& list, const Bytes& addr) {
	auto it = std::find(list.begin(), list.end(), addr);
	if (it == list.end()) return false;
	std::rotate(it, it + 1, list.end());
	return true;
}
static void wl1_push(const Bytes& addr) {
	if (!addr) return;
	if (!wl_touch(_firewall_local_addresses, addr)) {
		_firewall_local_addresses.push_back(addr);
	}
}
static bool wl2_push(const Bytes& addr) {
	if (!addr) return false;
	if (!wl_touch(_firewall_mentioned_addresses, addr)) {
		_firewall_mentioned_addresses.push_back(addr);
		return true;
	}
	return false;
}

// Helper: human-readable zone tag
static inline const char* zone_tag(bool is_backbone) {
	return is_backbone ? "WAN" : "LAN";
}
// Helper: short hash for logging
static std::string short_hash(const Bytes& h) {
	if (!h) return "none";
	return h.toHex().substr(0,8);
}
// The WLOG lines logged packets for a few destinations named in the source.
// That was a development aid left on in release builds, and its alias table
// grew with every link request and ratchet announce for those destinations,
// before the firewall had decided anything, and was never pruned. The calls
// stay as no-ops (the arguments are not evaluated).
#define WLOG(fmt, ...) do {} while(0)

// How readily a full path table lets a route go: the time since it was last
// heard or used, times its hops squared (a route over 0 hops counts as 1).
// A route twice as far must be heard four times as often to stay: one hop
// away it can go unheard 25 times as long as one five hops away, and a route
// just heard is never the one to go (RETICULUM_BEHAVIOUR.md §10).
static double path_staleness(double age, uint8_t hops) {
	if (age < 0) age = 0;
	double h = hops < 1 ? 1 : hops;
	return age * h * h;
}

// How long a path heard on an interface lasts, as Reticulum's
// path_timeout_from_interface(): shorter in access point and roaming mode
// (RETICULUM_BEHAVIOUR.md §17). The times are this library's, a seventh of
// Reticulum's (Type.h).
static uint32_t path_time_for(const Interface& iface) {
	if (iface) {
		if (iface.mode() == Type::Interface::MODE_ACCESS_POINT) return AP_PATH_TIME;
		if (iface.mode() == Type::Interface::MODE_ROAMING) return ROAMING_PATH_TIME;
	}
	return PATHFINDER_E;
}

// FIREWALL MODE: Check if an interface is the backbone
static bool is_backbone_interface(const Interface& iface) {
	return iface.is_backbone();
}

// Whether an announce for the destination is one from a backbone
// (RETICULUM_BEHAVIOUR.md §17): not one of the node's own destinations, and
// its route leads out of a backbone interface. As Reticulum's rule for
// announces_from_internal, by the route the announce gave.
static bool route_leads_to_backbone(const Bytes& destination_hash) {
	if (Transport::find_destination_from_hash(destination_hash)) return false;
	const Interface from = Transport::next_hop_interface(destination_hash);
	return from && is_backbone_interface(from);
}
static bool is_trusted_local_interface(const Interface& iface) {
	return iface.is_local_client();
}
// Human-readable packet type abbreviations
static const char* pkt_type_name(uint8_t t) {
	switch (t) {
		case 0: return "DATA";
		case 1: return "ANNC";
		case 2: return "LREQ";
		case 3: return "PROOF";
		default: return "?";
	}
}
// Human-readable context name for resource tracing
static const char* ctx_name(uint8_t ctx) {
	switch (ctx) {
		case 0x01: return "RESOURCE";
		case 0x02: return "RESOURCE_ADV";
		case 0x03: return "RESOURCE_REQ";
		case 0x04: return "RESOURCE_HMU";
		case 0x05: return "RESOURCE_PRF";
		case 0x06: return "RESOURCE_ICL";
		case 0x07: return "RESOURCE_RCL";
		default:   return nullptr;
	}
}
static inline bool is_resource_ctx(uint8_t ctx) {
	return ctx >= 0x01 && ctx <= 0x07;
}

// RETICULUM_BEHAVIOUR.md §6: a link request this node relays asks for no
// larger link MTU than both interfaces it crosses here can carry. raw is the
// request as it will go out on onward. False: drop the request (its mode is
// not one this node can re-encode, as Python drops it).
static bool fit_link_request_mtu(const Packet& request, const Interface& onward, Bytes& raw) {
	const uint16_t asked = Link::mtu_from_lr_packet(request);
	if (asked == 0) { return true; }
	auto without_mtu = [&raw]() { return raw.left(raw.size() - Type::Link::LINK_MTU_SIZE); };
	if (onward.HW_MTU() == 0 || !(onward.AUTOCONFIGURE_MTU() || onward.FIXED_MTU())) {
		DEBUG("Link request MTU: " + onward.toString() + " cannot carry a larger MTU, removing the request for one");
		raw = without_mtu();
		return true;
	}
	const Interface& arrived_on = request.receiving_interface();
	uint16_t fits = std::min(asked, onward.HW_MTU());
	if (arrived_on.HW_MTU() > 0) { fits = std::min(fits, arrived_on.HW_MTU()); }
	if (fits == asked) { return true; }
	// signalling_bytes() throws for a mode that is not enabled; uncaught,
	// that ended in std::terminate.
	try {
		raw = without_mtu() + Link::signalling_bytes(fits, Link::mode_from_lr_packet(request));
	}
	catch (std::exception& e) {
		DEBUGF("Link request MTU: %s, dropping the request", e.what());
		return false;
	}
	DEBUGF("Link request MTU: %u asked, %u fits between %s and %s", asked, fits,
	       arrived_on.toString().c_str(), onward.toString().c_str());
	return true;
}

/*static*/ Identity Transport::_identity({Type::NONE});

// CBA
/*static*/ Transport::Callbacks Transport::_callbacks;

// CBA Stats
/*static*/ uint32_t Transport::_packets_sent = 0;
/*static*/ uint32_t Transport::_packets_received = 0;
/*static*/ uint32_t Transport::_destinations_added = 0;
/*static*/ Transport::Activity Transport::_activity;
/*static*/ uint32_t Transport::_paths_evicted[5] = {0, 0, 0, 0, 0};
/*static*/ double Transport::_paths_evicted_age = 0;
/*static*/ uint32_t Transport::_paths_added = 0;
/*static*/ uint32_t Transport::_paths_refused = 0;
/*static*/ double Transport::_paths_last_summary = 0;
/*static*/ double Transport::_paths_last_list = 0;
/*static*/ size_t Transport::_last_memory = 0;
/*static*/ size_t Transport::_last_flash = 0;

/*static*/ void Transport::start(const Reticulum& reticulum_instance) {
	each_type(RNS_ANNOUNCE_TYPES_IGNORED, &Transport::ignore_destination_type);
	each_type(RNS_ANNOUNCE_TYPES_ALLOWED, &Transport::allow_destination_type);
	required_types_only(RNS_ANNOUNCE_TYPES_REQUIRED_ONLY != 0);

	INFO("Transport starting...");
	_jobs_running = true;
	_owner = reticulum_instance;

	// Initialize time-based variables *after* time offset update
	_jobs_last_run = OS::time();
	_links_last_checked = OS::time();
	_receipts_last_checked = OS::time();
	_announces_last_checked = OS::time();
	_tables_last_culled = OS::time();
	_last_saved = OS::time();

	// ensure required directories exist
	if (!OS::directory_exists(Reticulum::_cachepath)) {
		VERBOSE("No cache directory, creating...");
		if (!OS::create_directory(Reticulum::_cachepath)) {
			HEAD("Failed to create cache directory — packet cache will be unavailable", RNS::LOG_CRITICAL);
		}
	}

	if (!_identity) {
		char transport_identity_path[Type::Reticulum::FILEPATH_MAXSIZE];
		OS::join_path(transport_identity_path, sizeof(transport_identity_path), Reticulum::_storagepath, "transport_identity");
		DEBUG("Checking for transport identity...");
		try {
			if (OS::file_exists(transport_identity_path)) {
				_identity = Identity::from_file(transport_identity_path);
			}

			if (!_identity) {
				VERBOSE("No valid Transport Identity in storage, creating...");
				_identity = Identity();
				_identity.to_file(transport_identity_path);
			}
			else {
				VERBOSE("Loaded Transport Identity from storage");
			}
		}
		catch (std::exception& e) {
			ERRORF("Failed to check for transport identity, the contained exception was: %s", e.what());
		}
	}

// TODO
/*
	packet_hashlist_path = Reticulum::storagepath + "/packet_hashlist";
	if (!owner.is_connected_to_shared_instance()) {
		if (os.path.isfile(packet_hashlist_path)) {
			try {
			}
			catch (std::exception& e) {
				ERRORF("Could not load packet hashlist from storage, the contained exception was: %s", e.what());
			}
		}
	}
*/

	// Create transport-specific destination for path request
	Destination path_request_destination({Type::NONE}, Type::Destination::IN, Type::Destination::PLAIN, APP_NAME, "path.request");
	path_request_destination.set_packet_callback(path_request_handler);
	// CBA ACCUMULATES
	_control_destinations.insert(path_request_destination);
	// CBA ACCUMULATES
	_control_hashes.insert(path_request_destination.hash());
	NOTICE("PATH-REQ-DST: " + path_request_destination.hash().toHex().substr(0,8) + " — path requests to this hash will seed whitelist");

	// Create transport-specific destination for tunnel synthesize
	Destination tunnel_synthesize_destination({Type::NONE}, Type::Destination::IN, Type::Destination::PLAIN, APP_NAME, "tunnel.synthesize");
	tunnel_synthesize_destination.set_packet_callback(tunnel_synthesize_handler);
	// CBA BUG?
	// CBA ACCUMULATES
	_control_destinations.insert(tunnel_synthesize_destination);
	// CBA ACCUMULATES
	_control_hashes.insert(tunnel_synthesize_destination.hash());
	_tunnel_synthesize_hash = tunnel_synthesize_destination.hash();
	DEBUG("Created transport-specific tunnel synthesize destination " + tunnel_synthesize_destination.hash().toHex());

	_jobs_running = false;

	// CBA Threading

	if (true) {
		INFO("Transport mode is enabled");

		// Read in path table and then write and clean in case any entries are invalid
		read_path_table();
		DEBUG("Writing path table and cleaning caches to clean-up any orphaned paths/files");
		write_path_table();
		clean_cache_files();

		read_tunnel_table();

		// The identities of known destinations, saved with the paths.
		Identity::load_known_destinations();

		// Create transport-specific destination for probe requests
		if (Reticulum::probe_destination_enabled()) {
			Destination probe_destination(_identity, Type::Destination::IN, Type::Destination::SINGLE, APP_NAME, "probe");
			probe_destination.accepts_links(false);
			probe_destination.set_proof_strategy(Type::Destination::PROVE_ALL);
			DEBUG("Created probe responder destination " + probe_destination.hash().toHex());
			probe_destination.announce();
			NOTICE("Transport Instance will respond to probe requests on " + probe_destination.toString());
		}

		VERBOSE("Transport instance " + _identity.toString() + " started");
		_start_time = OS::time();
	}

// TODO
//#ifndef NDEBUG
	// CBA DEBUG
	dump_stats();
//#endif
}

/*static*/ void Transport::loop() {
	if (OS::time() > (_jobs_last_run + _job_interval)) {
		jobs();
		_jobs_last_run = OS::time();
	}
	release_held_announces();
	work_on_stamps();
	// A connection just made sends its tunnel synthesis (RETICULUM_BEHAVIOUR.md
	// §14). Outside jobs(): outbound() waits while _jobs_running is set.
	for (auto it = _interfaces.begin(); it != _interfaces.end(); ++it) {
		Interface& interface = it->second;
		if (interface.wants_tunnel()) {
			interface.wants_tunnel(false);
			synthesize_tunnel(interface);
		}
	}
}

// Set while a held announce is let back in through inbound(), which then
// leaves ingress control out: the local TCP server would credit it to whichever
// client sent data last, and could hold it again under a flooding one.
static bool releasing_held_announce = false;
// Announces ingress control could not hold: a source's or the total store full.
static uint32_t ingress_dropped = 0;

// Ingress control's round (RETICULUM_BEHAVIOUR.md §1): every 5 s, counted from
// the end of the previous round, each gate may let one held announce in, which
// then goes through inbound() again. Runs outside jobs(): outbound() waits
// while _jobs_running is set.
/*static*/ void Transport::release_held_announces() {
	static const uint64_t ROUND_MS = 5000;
	static uint64_t last_round_end = 0;
	if (ingress_clock() < last_round_end + ROUND_MS) { return; }
	std::vector<std::pair<HeldAnnounce, Interface>> releases;
	for (auto& [hash, interface] : _interfaces) {
		std::vector<HeldAnnounce> released;
		interface.release_held(released);
		for (auto& announce : released) {
			releases.push_back({announce, interface});
		}
	}
	last_round_end = ingress_clock();
	for (auto& [announce, interface] : releases) {
		VERBOSEF("[INGRESS] %s releasing a held announce (%u still held)", interface.toString().c_str(),
		         (unsigned)interface.held_announces());
		struct Releasing {
			Releasing() { releasing_held_announce = true; }
			~Releasing() { releasing_held_announce = false; }
		} releasing;
		Interface::Receiving receiving(interface, announce.signal);
		inbound(announce.raw, interface);
	}
}

/*static*/ uint32_t Transport::ingress_dropped_count() {
	return ingress_dropped;
}

/*static*/ size_t Transport::ingress_held_count() {
	size_t held = 0;
	for (auto& [hash, interface] : _interfaces) {
		held += interface.held_announces();
	}
	return held;
}

/*static*/ void Transport::jobs() {
	//TRACE("Transport::jobs()");

	// Heap telemetry: snapshot at jobs entry
	size_t _jobs_heap_entry = OS::heap_available();

	std::vector<Packet> outgoing;
	// Links whose watchdog runs once the jobs are done: it may send (a
	// keepalive, a LINKCLOSE), and outbound() waits for the jobs to finish.
	std::vector<Link> watched_links;
	std::set<Bytes> path_requests;
	int count;
	_jobs_running = true;

	// Where a slow run goes: one [JOBS] line when a run takes 100 ms or more.
	const uint32_t jobs_t0 = OS::micros32();
	uint32_t jobs_t_links = jobs_t0, jobs_t_receipts = jobs_t0, jobs_t_announces = jobs_t0, jobs_t_culls = jobs_t0;
	uint16_t jobs_retransmitted = 0;

	try {
		if (!_jobs_locked) {

			// Process active and pending link lists
			if (OS::time() > (_links_last_checked + _links_check_interval)) {
				std::set<Link> pending_links(_pending_links);
				for (auto& link : pending_links) {
					watched_links.push_back(link);
					if (link.status() == Type::Link::CLOSED) {
						// If we are not a Transport Instance, finding a pending link
						// that was never activated will trigger removal of the path
						// via the link's interface, leaving backup paths intact.
						if (false) {
							// Remove only the path on the failed link's interface,
							// so other paths (e.g. LoRa) survive the failure.
							Interface failed_iface = link.attached_interface();
							if (failed_iface) {
								DEBUG("Removing path to " + link.destination().hash().toHex() + " via " + failed_iface.toString() + " (link closed, backup paths survive)");
								mark_path_unresponsive(link.destination().hash(), failed_iface.get_hash());
							} else {
								expire_path(link.destination().hash());
							}

							// If we are connected to a shared instance, it will take
							// care of sending out a new path request. If not, we will
							// send one directly.
							if (!_owner.is_connected_to_shared_instance()) {
								double last_path_request = 0;
								auto iter = flatmap_find(_path_requests, link.destination().hash());
								if (iter != _path_requests.end()) {
									last_path_request = (*iter).second;
								}

								if ((OS::time() - last_path_request) > Type::Transport::PATH_REQUEST_MI) {
									DEBUG("Trying to rediscover path for " + link.destination().hash().toHex() + " since an attempted link was never established");
									//if (path_requests.find(link.destination().hash()) == path_requests.end()) {
									if (path_requests.count(link.destination().hash()) == 0) {
										// CBA ACCUMULATES
										path_requests.insert(link.destination().hash());
									}
								}
							}
						}

						_pending_links.erase(link);
					}
				}
				std::set<Link> active_links(_active_links);
				for (auto& link : active_links) {
					watched_links.push_back(link);
					if (link.status() == Type::Link::CLOSED) {
						_active_links.erase(link);
					}
				}

				_links_last_checked = OS::time();
			}

			jobs_t_links = OS::micros32();

			// Process receipts list for timed-out packets
			if (OS::time() > (_receipts_last_checked + _receipts_check_interval)) {
				while (_receipts.size() > Type::Transport::MAX_RECEIPTS) {
					PacketReceipt culled_receipt = _receipts.front();
					_receipts.pop_front();
					culled_receipt.set_timeout(-1);
					culled_receipt.check_timeout();
				}

				std::list<PacketReceipt> cull_receipts;
				for (auto& receipt : _receipts) {
					receipt.check_timeout();
					if (receipt.status() != Type::PacketReceipt::SENT) {
						cull_receipts.push_back(receipt);
					}
				}
				// CBA since modifying of collection while iterating is forbidden
				// A concluded receipt leaves the list (the loop went over the
				// wrong list, and they all stayed; upstream microReticulum
				// b2dc394).
				for (auto& receipt : cull_receipts) {
					_receipts.remove(receipt);
				}

				_receipts_last_checked = OS::time();
			}

			jobs_t_receipts = OS::micros32();

			// Process announces needing retransmission
			if (OS::time() > (_announces_last_checked + _announces_check_interval)) {
				DEBUG("DIAG: ANNOUNCE-TBL size=" + std::to_string(_announce_table.size()));
				// Every finished entry goes in this pass (Python deletes them
				// all at once); erasing used to end the pass, so at most one
				// finished entry went per check and the table could outgrow it.
				for (auto it = _announce_table.begin(); it != _announce_table.end(); ) {
					const Bytes& destination_hash = it->first;
					AnnounceEntry& announce_entry = it->second;
//TRACE("[0] announce entry data size: " + std::to_string(announce_entry._packet.data().size()));
					DEBUG("DIAG: ANNOUNCE-ENTRY dest=" + destination_hash.toHex().substr(0,8) + " retries=" + std::to_string(announce_entry._retries) + " block=" + std::to_string(announce_entry._block_rebroadcasts) + " timeout_in=" + std::to_string(announce_entry._retransmit_timeout - OS::time()));
					if (announce_entry._retries > 0 && announce_entry._retries >= Type::Transport::LOCAL_REBROADCASTS_MAX) {
						TRACE("Completed announce processing for " + destination_hash.toHex() + ", local rebroadcast limit reached");
						it = _announce_table.erase(it);
						continue;
					}
					else if (announce_entry._retries > Type::Transport::PATHFINDER_R) {
						DEBUG("DIAG: ANNOUNCE-CULL dest=" + destination_hash.toHex().substr(0,8) + " retries=" + std::to_string(announce_entry._retries) + " reason=retry_limit");
						TRACE("Completed announce processing for " + destination_hash.toHex() + ", retry limit reached");
						it = _announce_table.erase(it);
						continue;
					}
					else {
						if (OS::time() > announce_entry._retransmit_timeout) {
							TRACE("Performing announce processing for " + destination_hash.toHex() + "...");
							announce_entry._retransmit_timeout = OS::time() + Type::Transport::PATHFINDER_G + Type::Transport::PATHFINDER_RW;
							announce_entry._retries += 1;
							++jobs_retransmitted;
							Type::Packet::context_types announce_context = Type::Packet::CONTEXT_NONE;
							if (announce_entry._block_rebroadcasts) {
								announce_context = Type::Packet::PATH_RESPONSE;
							}
							else {
								++_activity.announces_rebroadcast;
							}
							Identity announce_identity(Identity::recall(announce_entry._packet.destination_hash()));
							//Destination announce_destination(announce_identity, Type::Destination::OUT, Type::Destination::SINGLE, "unknown", "unknown");
							//announce_destination.hash(announce_entry._packet.destination_hash());
							Destination announce_destination(announce_identity, Type::Destination::OUT, Type::Destination::SINGLE, announce_entry._packet.destination_hash());
							//P announce_destination.hexhash = announce_destination.hash.hex()

//if (announce_entry._attached_interface) {
//TRACE("[1] interface is valid");
//TRACE("[1] interface: " + announce_entry._attached_interface.debugString());
//TRACE("[1] interface: " + announce_entry._attached_interface.toString());
//}
							Packet new_packet(
								announce_destination,
								//{Type::NONE},
								announce_entry._attached_interface,
								//{Type::NONE},
								announce_entry._packet.data(),
								Type::Packet::ANNOUNCE,
								announce_context,
								Type::Transport::TRANSPORT,
								Type::Packet::HEADER_2,
								Transport::_identity.hash(),
								true,
								announce_entry._packet.context_flag()
							);

							new_packet.hops(announce_entry._hops);
							if (announce_entry._block_rebroadcasts) {
								DEBUG("Rebroadcasting announce as path response for " + announce_destination.hash().toHex() + " with hop count " + std::to_string(new_packet.hops()));
								DEBUG("DIAG: SENDING PATH-RESP announce for " + announce_destination.hash().toHex().substr(0,8) + " hops=" + std::to_string(new_packet.hops()) + " attached=" + (announce_entry._attached_interface ? announce_entry._attached_interface.toString() : "NONE"));
							}
							else {
								DEBUG("Rebroadcasting announce for " + announce_destination.hash().toHex() + " with hop count " + std::to_string(new_packet.hops()));
							}
							
							outgoing.push_back(new_packet);

							// This handles an edge case where a peer sends a past
							// request for a destination just after an announce for
							// said destination has arrived, but before it has been
							// rebroadcast locally. In such a case the actual announce
							// is temporarily held, and then reinserted when the path
							// request has been served to the peer.
							auto iter =_held_announces.find(destination_hash);
							if (iter != _held_announces.end()) {
								auto held_entry = (*iter).second;
								_held_announces.erase(iter);
								// destination_hash refers to the key of the entry
								// erased next: copy it first (it was read after the
								// erase, a use after free).
								const Bytes held_hash = destination_hash;
								// The entry's members are const, so it is replaced:
								// erased, and the held one put in its place (before
								// the next entry, so this pass does not visit it).
								it = _announce_table.erase(it);
								_announce_table.insert(it, {held_hash, held_entry});
								DEBUG("Reinserting held announce into table");
								continue;
							}
						}
					}
					++it;
				}

				_announces_last_checked = OS::time();
			}

			process_announce_queues();

			jobs_t_announces = OS::micros32();

			// Forget announce rate entries nothing needs any more, once a minute.
			if (OS::time() > _announce_rate_culled + 60) {
				_announce_rate_culled = OS::time();
				_announce_rate_table.cull(_announce_rate_culled);
			}

			// Cull held announces that are older than 60 seconds or if map exceeds cap
			{
				const double held_timeout = 60.0;
				const uint16_t held_maxsize = 32;
				auto iter = _held_announces.begin();
				while (iter != _held_announces.end()) {
					if (OS::time() > ((*iter).second._timestamp + held_timeout)) {
						DEBUG("Culling expired held announce for " + (*iter).first.toHex());
						iter = _held_announces.erase(iter);
					} else {
						++iter;
					}
				}
				while (_held_announces.size() > held_maxsize) {
					DEBUG("Culling oldest held announce (cap " + std::to_string(held_maxsize) + ")");
					_held_announces.erase(_held_announces.begin());
				}
			}

			// Cull the packet hashlist if it has reached its max size
			if (_packet_hashlist.size() > _hashlist_maxsize) {
				size_t excess = _packet_hashlist.size() - _hashlist_maxsize;
				_packet_hashlist.erase(_packet_hashlist.begin(), _packet_hashlist.begin() + excess);
			}

#ifdef FIREWALL_MODE
			// Cull the firewall mentioned addresses if it has reached its max size
			if (_firewall_mentioned_addresses.size() > _firewall_maxsize) {
				size_t excess = _firewall_mentioned_addresses.size() - _firewall_maxsize;
				_firewall_mentioned_addresses.erase(_firewall_mentioned_addresses.begin(), _firewall_mentioned_addresses.begin() + excess);
			}

			// Cull the firewall local addresses if it has reached its max size
			if (_firewall_local_addresses.size() > _firewall_maxsize) {
				size_t excess = _firewall_local_addresses.size() - _firewall_maxsize;
				_firewall_local_addresses.erase(_firewall_local_addresses.begin(), _firewall_local_addresses.begin() + excess);
			}
#endif

			// Cull the path request tags list if it has reached its max size:
			// as in Reticulum, the full list becomes the previous generation
			// and a new one starts, so the newest tags are always kept. Cut
			// in the set's order, the tags that went were the lowest, not the
			// oldest, and a request just passed on could come back and be
			// passed on again (upstream microReticulum ae5b221).
			if (_discovery_pr_tags.size() > _max_pr_tags) {
				_discovery_pr_tags_prev.swap(_discovery_pr_tags);
				_discovery_pr_tags.clear();
			}

			jobs_t_culls = OS::micros32();

			if (OS::time() > (_tables_last_culled + _tables_cull_interval)) {

				// CBA Disabled following since we're calling immediately after adding to path table now
				// Cull the path table if it has reached its max size
				//cull_path_table();

				// Cull the reverse table according to timeout
				std::vector<Bytes> stale_reverse_entries;
				for (const auto& [packet_hash, reverse_entry] : _reverse_table) {
					if (OS::time() > (reverse_entry._timestamp + REVERSE_TIMEOUT)) {
						stale_reverse_entries.push_back(packet_hash);
					}
				}

				// Cull the link table according to timeout
				std::vector<Bytes> stale_links;
				for (const auto& [link_id, link_entry] : _link_table) {
					if (link_entry._validated) {
						if (OS::time() > (link_entry._timestamp + LINK_TIMEOUT)) {
							stale_links.push_back(link_id);
						}
					}
					else {
						if (OS::time() > link_entry._proof_timeout) {
							stale_links.push_back(link_id);

							double last_path_request = 0.0;
							const auto& iter = flatmap_find(_path_requests, link_entry._destination_hash);
							if (iter != _path_requests.end()) {
								last_path_request = (*iter).second;
							}

							uint8_t lr_taken_hops = link_entry._hops;

							bool path_request_throttle = (OS::time() - last_path_request) < PATH_REQUEST_MI;
							bool path_request_conditions = false;
							
							// If the path has been invalidated between the time of
							// making the link request and now, try to rediscover it
							if (!has_path(link_entry._destination_hash)) {
								DEBUG("Trying to rediscover path for " + link_entry._destination_hash.toHex() + " since an attempted link was never established, and path is now missing");
								path_request_conditions = true;
							}

							// If this link request was originated from a local client
							// attempt to rediscover a path to the destination, if this
							// has not already happened recently.
							else if (!path_request_throttle && lr_taken_hops == 0) {
								DEBUG("Trying to rediscover path for " + link_entry._destination_hash.toHex() + " since an attempted local client link was never established");
								path_request_conditions = true;
							}

							// If the link destination was previously only 1 hop
							// away, this likely means that it was local to one
							// of our interfaces, and that it roamed somewhere else.
							// In that case, try to discover a new path.
							else if (!path_request_throttle && hops_to(link_entry._destination_hash) == 1) {
								DEBUG("Trying to rediscover path for " + link_entry._destination_hash.toHex() + " since an attempted link was never established, and destination was previously local to an interface on this instance");
								path_request_conditions = true;
							}

							// If the link destination was previously only 1 hop
							// away, this likely means that it was local to one
							// of our interfaces, and that it roamed somewhere else.
							// In that case, try to discover a new path.
							else if ( !path_request_throttle and lr_taken_hops == 1) {
								DEBUG("Trying to rediscover path for " + link_entry._destination_hash.toHex() + " since an attempted link was never established, and link initiator is local to an interface on this instance");
								path_request_conditions = true;
							}

							if (path_request_conditions) {
								if (path_requests.count(link_entry._destination_hash) == 0) {
									// CBA ACCUMULATES
									path_requests.insert(link_entry._destination_hash);
								}

								if (false) {
									// Remove the failed outbound interface's path,
									// leaving backup paths (e.g. LoRa) intact so
									// select_path() falls through naturally.
									if (link_entry._outbound_interface) {
										DEBUG("Removing path to " + link_entry._destination_hash.toHex() + " via " + link_entry._outbound_interface.toString() + " (link establishment failed, backup paths survive)");
										mark_path_unresponsive(link_entry._destination_hash, link_entry._outbound_interface.get_hash());
									} else {
										expire_path(link_entry._destination_hash);
									}
								}
							}
						}
					}
				}

				// Cull the path table: remove expired entries and empty deques
				std::vector<Bytes> stale_paths;
				{
					double now = OS::time();
					for (auto& [destination_hash, deque] : _destination_table) {
						// Remove expired individual entries
						deque.erase(std::remove_if(deque.begin(), deque.end(),
							[now](const PathEntry& e) { return e.is_expired(now); }),
							deque.end());

						// Remove entries whose interface no longer exists
						deque.erase(std::remove_if(deque.begin(), deque.end(),
							[](const PathEntry& e) {
								Interface iface = find_interface_from_hash(e.receiving_interface);
								return !iface;
							}), deque.end());

						if (deque.empty()) {
							stale_paths.push_back(destination_hash);
						}
					}
					for (const auto& destination_hash : stale_paths) {
						_destination_table.erase(destination_hash);
						DEBUG("Path to " + destination_hash.toHex() + " timed out and was removed");
					}
				}

				// Cull the pending discovery path requests table
				std::vector<Bytes> stale_discovery_path_requests;
				for (const auto& [destination_hash, path_entry] : _discovery_path_requests) {
					if (OS::time() > path_entry._timeout) {
						stale_discovery_path_requests.push_back(destination_hash);
						NOTICE("DISCOVERY-EXPIRED: path request for " + destination_hash.toHex().substr(0,8) + " timed out after " + std::to_string((int)Type::Transport::PATH_REQUEST_TIMEOUT) + "s");
					}
				}

				// Cull the path requests table, as Reticulum does after
				// PATH_REQUEST_GATE_TIMEOUT (it throttles rediscovery, and the
				// distance limit takes an announce one of these waits for)
				{
					std::vector<Bytes> stale_path_requests;
					for (const auto& [destination_hash, timestamp] : _path_requests) {
						if (OS::time() > (timestamp + PATH_REQUEST_GATE_TIMEOUT)) {
							stale_path_requests.push_back(destination_hash);
						}
					}
					for (const Bytes& destination_hash : stale_path_requests) {
						flatmap_erase(_path_requests, destination_hash);
					}
				}

				// Cull pending local path requests for interfaces that no longer exist
				{
					std::vector<Bytes> stale_plpr;
					for (const auto& [destination_hash, iface_hash] : _pending_local_path_requests) {
						if (_interfaces.count(iface_hash) == 0) {
							stale_plpr.push_back(destination_hash);
						}
					}
					for (const Bytes& destination_hash : stale_plpr) {
						_pending_local_path_requests.erase(destination_hash);
					}
				}

				// Cull the tunnel table
				count = 0;
				std::vector<Bytes> stale_tunnels;
				for (const auto& [tunnel_id, tunnel_entry] : _tunnels) {
					if (OS::time() > tunnel_entry._expires) {
						stale_tunnels.push_back(tunnel_id);
						TRACE("Tunnel " + tunnel_id.toHex() + " timed out and was removed");
					}
					else {
						std::vector<Bytes> stale_tunnel_paths;
						for (const auto& [destination_hash, destination_entry] : tunnel_entry._serialised_paths) {
							if (OS::time() > (destination_entry._timestamp + DESTINATION_TIMEOUT)) {
								stale_tunnel_paths.push_back(destination_hash);
								TRACE("Tunnel path to " + destination_hash.toHex() + " timed out and was removed");
							}
						}

						//for (const auto& destination_hash : stale_tunnel_paths) {
						for (const Bytes& destination_hash : stale_tunnel_paths) {
							const_cast<TunnelEntry&>(tunnel_entry)._serialised_paths.erase(destination_hash);
							++count;
						}
					}
				}
				if (count > 0) {
					TRACE("Removed " + std::to_string(count) + " tunnel paths");
				}
				
				remove_reverse_entries(stale_reverse_entries);
				remove_links(stale_links);
				remove_paths(stale_paths);
				remove_discovery_path_requests(stale_discovery_path_requests);
				remove_tunnels(stale_tunnels);

//#ifndef NDEBUG
				dump_stats();
//#endif

				_tables_last_culled = OS::time();
			}

			// CBA Periodically persist data
			//if (OS::time() > (_last_saved + _save_interval)) {
			//	persist_data();
			//	_last_saved = OS::time();
			//}
		}
		else {
			// Transport jobs were locked, do nothing
		}
	}
	catch (std::exception& e) {
		ERROR("An exception occurred while running Transport jobs.");
		ERRORF("The contained exception was: %s", e.what());
	}

	_jobs_running = false;

	{
		const uint32_t jobs_t_end = OS::micros32();
		if (jobs_t_end - jobs_t0 >= 100000 && jobs_t_culls != jobs_t0) {
			OS::console("[JOBS] t=%lu %lums links=%lu receipts=%lu announces=%lu/%u culls=%lu tables=%lu\r\n",
			              (unsigned long)OS::millis32(), (unsigned long)((jobs_t_end - jobs_t0) / 1000),
			              (unsigned long)((jobs_t_links - jobs_t0) / 1000),
			              (unsigned long)((jobs_t_receipts - jobs_t_links) / 1000),
			              (unsigned long)((jobs_t_announces - jobs_t_receipts) / 1000), (unsigned)jobs_retransmitted,
			              (unsigned long)((jobs_t_culls - jobs_t_announces) / 1000),
			              (unsigned long)((jobs_t_end - jobs_t_culls) / 1000));
		}
	}

	// Heap telemetry: snapshot at jobs exit (MUTED)
	// {
	// 	size_t _jobs_heap_exit = OS::heap_available();
	// 	int _jobs_delta = (int)_jobs_heap_exit - (int)_jobs_heap_entry;
	// 	if (_jobs_delta < -64 || _jobs_delta > 64) {
	// 		VERBOSEF("[HEAP-TEL] jobs: %d bytes (heap=%u)", _jobs_delta, (uint32_t)_jobs_heap_exit);
	// 	}
	// }

	// The links' watchdogs (Link::watchdog_job); one closed now leaves the
	// tables at the next pass.
	for (auto& link : watched_links) {
		try {
			link.watchdog_job();
		}
		catch (std::exception& e) {
			ERRORF("Link watchdog failed: %s", e.what());
		}
	}

	// CBA send announce retransmission packets
	for (auto& packet : outgoing) {
		DEBUG("DIAG: OUTGOING announce dest=" + packet.destination_hash().toHex().substr(0,8) + " type=" + std::to_string(packet.packet_type()) + " ctx=" + std::to_string(packet.context()) + " attached=" + (packet.attached_interface() ? packet.attached_interface().toString() : "NONE"));
		packet.send();
	}

	// CBA send link-related path requests
	for (auto& destination_hash : path_requests) {
		request_path(destination_hash);
	}

	make_deferred_announces();
}

/*static*/ void Transport::defer_announce(const Destination& destination, const Bytes& app_data, const Interface& attached_interface, const Bytes& tag, double due) {
	_deferred_announces.push_back({destination, app_data, attached_interface, tag, due});
}

// The announces their destinations put off (RETICULUM_BEHAVIOUR.md §8, "One
// announce a second") that are due. Outside the jobs: outbound() waits while
// _jobs_running is set.
/*static*/ void Transport::make_deferred_announces() {
	if (_deferred_announces.empty()) { return; }
	const double now = OS::time();
	std::vector<DeferredAnnounce> due;
	for (auto it = _deferred_announces.begin(); it != _deferred_announces.end();) {
		if (now >= it->due) {
			due.push_back(*it);
			it = _deferred_announces.erase(it);
		}
		else {
			++it;
		}
	}
	for (auto& entry : due) {
		entry.destination.make_deferred_announce(entry.app_data, entry.attached_interface, entry.tag);
	}
}

/*static*/ void Transport::transmit(Interface& interface, const Bytes& raw) {
	transmit(interface, raw, false);
}

/*static*/ void Transport::transmit(Interface& interface, const Bytes& raw, bool far) {
	TRACE("Transport::transmit()");
	// CBA
	if (_callbacks._transmit_packet) {
		try {
			_callbacks._transmit_packet(raw, interface);
		}
		catch (std::exception& e) {
			DEBUG("Error while executing transmit packet callback. The contained exception was: " + std::string(e.what()));
		}
	}
	try {
		//if hasattr(interface, "ifac_identity") and interface.ifac_identity != None:
		if (interface.ifac_identity()) {
			// Calculate packet access code by signing the raw packet
			// and taking the last ifac_size bytes of the signature
			Bytes signature = interface.ifac_id().sign(raw);
			Bytes ifac = signature.right(interface.ifac_size());

			// Generate mask via HKDF
			Bytes mask = Cryptography::hkdf(
				raw.size() + interface.ifac_size(),
				ifac,
				interface.ifac_key()
			);

			// Set IFAC flag in header byte 0
			uint8_t new_header0 = raw[0] | 0x80;
			uint8_t new_header1 = raw[1];

			// Assemble new payload: new_header + ifac + raw[2:]
			Bytes new_raw;
			new_raw.append(new_header0);
			new_raw.append(new_header1);
			new_raw.append(ifac);
			new_raw.append(raw.mid(2));

			// Mask payload
			Bytes masked_raw;
			for (size_t i = 0; i < new_raw.size(); i++) {
				if (i == 0) {
					// Mask first header byte, keep IFAC flag set
					masked_raw.append((uint8_t)((new_raw[i] ^ mask[i]) | 0x80));
				}
				else if (i == 1 || i > (size_t)(interface.ifac_size() + 1)) {
					// Mask second header byte and payload
					masked_raw.append((uint8_t)(new_raw[i] ^ mask[i]));
				}
				else {
					// Don't mask the IFAC itself
					masked_raw.append(new_raw[i]);
				}
			}

			// Send it
			_sending_far = far;
			interface.send_outgoing(masked_raw);
			_sending_far = false;
		}
		else {
			_sending_far = far;
			interface.send_outgoing(raw);
			_sending_far = false;
		}
	}
	catch (std::exception& e) {
		_sending_far = false;
		ERROR("Error while transmitting on " + interface.toString() + ". The contained exception was: " + e.what());
	}
}

/*static*/ bool Transport::outbound(Packet& packet) {
	TRACE("Transport::outbound()");
	++_packets_sent;

	if (!packet.destination()) {
		//throw std::invalid_argument("Can not send packet with no destination.");
		ERROR("Can not send packet with no destination");
		return false;
	}

	TRACE("Transport::outbound: destination=" + packet.destination_hash().toHex() + " hops=" + std::to_string(packet.hops()));

	while (_jobs_running) {
		TRACE("Transport::outbound: sleeping...");
		OS::sleep(0.0005);
	}

	JobsLock jobs_lock;

	bool sent = false;
	double outbound_time = OS::time();

	// Check if we have a known path for the destination in the path table
	if (packet.packet_type() != Type::Packet::ANNOUNCE && packet.destination().type() != Type::Destination::PLAIN && packet.destination().type() != Type::Destination::GROUP && has_path(packet.destination_hash())) {
		// ── Multi-path hedging ───────────────────────────────────────
		// Walk all paths in score order (best first).  Each path gets
		// the packet.  If the path is stale (multi-hop transport only,
		// hops >= 2), fire a path_request to refresh it AND continue to
		// the next-best path so delivery isn't gated on a dead route.
		// The first fresh path stops the hedge.
		TRACE("Transport::outbound: Path to destination is known, hedging...");
		std::vector<PathEntry> paths = select_all_paths(packet.destination_hash());
		for (auto& entry : paths) {
			uint8_t hops = entry.hops;
			Interface outbound_interface = find_interface_from_hash(entry.receiving_interface);
			Bytes nh = entry.next_hop;

			if (!outbound_interface) continue;

			// ── Build and transmit on this path ─────────────────
			if (hops > 1) {
				TRACE("Forwarding packet to next closest interface...");
				if (packet.header_type() == Type::Packet::HEADER_1) {
					uint8_t new_flags = (Type::Packet::HEADER_2) << 6 | (Type::Transport::TRANSPORT) << 4 | (packet.flags() & 0b00001111);
					Bytes new_raw(512);
					new_raw << new_flags;
					new_raw << packet.raw().mid(1,1);
					new_raw << nh;
					new_raw << packet.raw().mid(2);
					transmit(outbound_interface, new_raw);
					sent = true;
				}
			}
			else if (hops == 1 && _owner.is_connected_to_shared_instance()) {
				TRACE("Transport::outbound: Sending packet for directly connected interface to shared instance...");
				if (packet.header_type() == Type::Packet::HEADER_1) {
					uint8_t new_flags = (Type::Packet::HEADER_2) << 6 | (Type::Transport::TRANSPORT) << 4 | (packet.flags() & 0b00001111);
					Bytes new_raw(512);
					new_raw << new_flags;
					new_raw << packet.raw().mid(1, 1);
					new_raw << nh;
					new_raw << packet.raw().mid(2);
					transmit(outbound_interface, new_raw);
					sent = true;
				}
			}
			else {
				TRACE("Transport::outbound: Sending packet over directly connected interface...");
				transmit(outbound_interface, packet.raw());
				sent = true;
			}

			// ── Staleness check (all hops) ────────────────────
			// Applies to ALL paths, not just multi-hop. A hops=1 path
			// through a migrated/disconnected client will go stale and
			// the hedge falls through to the next-best path (e.g. backbone).
			double now = OS::time();
			bool is_stale = ((now - entry.timestamp) > (double)Type::Transport::PATH_STALE_THRESHOLD);

			if (is_stale) {
				// Fire path_request on this path's interface to probe liveness
				request_path(packet.destination_hash(), outbound_interface);

				// Shorten expiry so dead paths don't duplicate forever
				auto iter = _destination_table.find(packet.destination_hash());
				if (iter != _destination_table.end()) {
					for (auto& e : iter->second) {
						if (e.packet_hash == entry.packet_hash) {
							double shortened = now + (double)Type::Transport::PATH_STALE_THRESHOLD;
							if (shortened < e.expires) {
								e.expires = shortened;
							}
							break;
						}
					}
				}
				// Continue to next-best path (hedge)
			} else {
				// Fresh path — delivery covered, stop hedging
				break;
			}
		}
		// ── No path succeeded ─────────────────────────────────
		if (!sent) {
			WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (?) - NO-PATH hops=" + std::to_string(packet.hops()) + " — all paths failed, dropped");
		}
	}
	// If we don't have a known path for the destination, we'll
	// broadcast the packet on all outgoing interfaces, or the
	// just the relevant interface if the packet has an attached
	// interface, or belongs to a link.
	else {
		TRACE("Transport::outbound: Path to destination is unknown");
		bool stored_hash = false;
#if defined(INTERFACES_SET)
		for (const Interface& interface : _interfaces) {
#elif defined(INTERFACES_LIST)
		for (Interface& interface : _interfaces) {
#elif defined(INTERFACES_MAP)
		for (auto& [hash, interface] : _interfaces) {
#endif
			TRACE("Transport::outbound: Checking interface " + interface.toString());
			if (interface.OUT()) {
				bool should_transmit = true;

				if (packet.destination().type() == Type::Destination::LINK) {
					if (!packet.destination_link()) throw std::invalid_argument("Packet is not associated with a Link");
					if (packet.destination_link().status() == Type::Link::CLOSED) {
						TRACE("Transport::outbound: Pscket destination is link-closed, not transmitting");
						should_transmit = false;
					}
					// A link's packets go out on its interface only, as in
					// Reticulum: they went out on every one (upstream
					// microReticulum 3153a00).
					else if (packet.destination_link().attached_interface() && interface != packet.destination_link().attached_interface()) {
						TRACE("Transport::outbound: Packet destination link has different attached interface, not transmitting");
						should_transmit = false;
					}
				}
				
				if (packet.attached_interface() && interface != packet.attached_interface()) {
					TRACE("Transport::outbound: Packet has wrong attached interface, not transmitting");
					should_transmit = false;
				}

				if (packet.packet_type() == Type::Packet::ANNOUNCE) {
#ifdef FIREWALL_MODE
					// Firewall mode: LAN announces go to every interface
					// including WAN, and whitelisted WAN announces go to every
					// LAN interface, but for the two rules of
					// RETICULUM_BEHAVIOUR.md §17. Only slow interfaces (LoRa)
					// have an announce cap (§7). Reticulum's other mode rules
					// are not applied here.
					if (packet.attached_interface() && interface == packet.attached_interface()) {
						// If the announce is pinned to a specific interface,
						// only transmit on that one: a path response goes out
						// whatever the interface's rules.
					} else if (!packet.attached_interface()) {
						// No attached_interface means broadcast to all.
						if (interface.mode() == Type::Interface::MODE_ACCESS_POINT) {
							// As in Reticulum: none on an interface in access
							// point mode, the node's own included.
							TRACE("Blocking announce broadcast on " + interface.toString() + " due to AP mode");
							should_transmit = false;
							++_activity.announces_kept_off;
						} else if (!interface.announces_from_backbone() && route_leads_to_backbone(packet.destination_hash())) {
							// None whose route leads to a backbone, on an
							// interface that takes none from there; the
							// node's own and its other neighbours' still go.
							TRACE("Blocking announce broadcast on " + interface.toString() + ": its route leads to a backbone");
							should_transmit = false;
							++_activity.announces_kept_off;
						} else if (!announce_cap_allows(interface, packet, outbound_time)) {
							should_transmit = false;
						}
					} else {
						should_transmit = false;
					}
#else
					if (!packet.attached_interface()) {
						TRACE("Transport::outbound: Packet has no attached interface");
						if (interface.mode() == Type::Interface::MODE_ACCESS_POINT) {
							TRACE("Blocking announce broadcast on " + interface.toString() + " due to AP mode");
							should_transmit = false;
						}
						else if (interface.mode() == Type::Interface::MODE_ROAMING) {
							//local_destination = next((d for d in Transport.destinations if d.hash == packet.destination_hash), None)
							//Destination local_destination({Type::NONE});
#if defined(DESTINATIONS_SET)
							bool found_local = false;
							for (auto& destination : _destinations) {
								if (destination.hash() == packet.destination_hash()) {
									//local_destination = destination;
									found_local = true;
									break;
								}
							}
                            //if local_destination != None:
							//if (local_destination) {
							if (found_local) {
#elif defined(DESTINATIONS_MAP)
							auto iter = _destinations.find(packet.destination_hash());
							//if (iter != _destinations.end()) {
							//	local_destination = (*iter).second;
							//}
							if (iter != _destinations.end()) {
#endif
								TRACE("Allowing announce broadcast on roaming-mode interface from instance-local destination");
							}
							else {
								const Interface& from_interface = next_hop_interface(packet.destination_hash());
								//if from_interface == None or not hasattr(from_interface, "mode"):
								if (!from_interface || from_interface.mode() == Type::Interface::MODE_NONE) {
									should_transmit = false;
									if (!from_interface) {
										TRACE("Blocking announce broadcast on " + interface.toString() + " since next hop interface doesn't exist");
									}
									else if (from_interface.mode() == Type::Interface::MODE_NONE) {
										TRACE("Blocking announce broadcast on " + interface.toString() + " since next hop interface has no mode configured");
									}
								}
								else {
									if (from_interface.mode() == Type::Interface::MODE_ROAMING) {
										TRACE("Blocking announce broadcast on " + interface.toString() + " due to roaming-mode next-hop interface");
										should_transmit = false;
									}
									else if (from_interface.mode() == Type::Interface::MODE_BACKBONE) {
										TRACE("Blocking announce broadcast on " + interface.toString() + " due to backbone-mode next-hop interface");
										should_transmit = false;
									}
								}
							}
						}
						else if (interface.mode() == Type::Interface::MODE_BACKBONE) {
							//local_destination = next((d for d in Transport.destinations if d.hash == packet.destination_hash), None)
							// next and filter pattern?
							// next(iterable, default)
							// list comprehension: [x for x in xyz if x in a]
							// CBA TODO confirm that above pattern just selects the first matching destination
#if defined(DESTINATIONS_SET)
							//Destination local_destination({Type::Destination::NONE});
							bool found_local = false;
							for (auto& destination : _destinations) {
								if (destination.hash() == packet.destination_hash()) {
									//local_destination = destination;
									found_local = true;
									break;
								}
							}
                            //if local_destination != None:
							//if (local_destination) {
							if (found_local) {
#elif defined(DESTINATIONS_MAP)
							auto iter = _destinations.find(packet.destination_hash());
							if (iter != _destinations.end()) {
#endif
								TRACE("Allowing announce broadcast on backbone-mode interface from instance-local destination");
							}
							else {
								const Interface& from_interface = next_hop_interface(packet.destination_hash());
								if (!from_interface || from_interface.mode() == Type::Interface::MODE_NONE) {
									should_transmit = false;
									if (!from_interface) {
										TRACE("Blocking announce broadcast on " + interface.toString() + " since next hop interface doesn't exist");
									}
									else if (from_interface.mode() == Type::Interface::MODE_NONE) {
										TRACE("Blocking announce broadcast on "  + interface.toString() + " since next hop interface has no mode configured");
									}
								}
								else {
									if (from_interface.mode() == Type::Interface::MODE_ROAMING) {
										TRACE("Blocking announce broadcast on " + interface.toString() + " due to roaming-mode next-hop interface");
										should_transmit = false;
									}
								}
							}
						}
						else {
							// Currently, annouces originating locally are always
							// allowed, and do not conform to bandwidth caps.
							// TODO: Rethink whether this is actually optimal.
							if (packet.hops() > 0) {

// TODO
								bool queued_announces = (interface.announce_queue().size() > 0);
								if (!queued_announces && outbound_time > interface.announce_allowed_at()) {
									uint16_t wait_time = 0;
									if (interface.bitrate() > 0 && interface.announce_cap() > 0) {
										uint16_t tx_time = (packet.raw().size() * 8) / interface.bitrate();
										wait_time = (tx_time / interface.announce_cap());
									}
#if defined(INTERFACES_SET)
									const_cast<Interface&>(interface).announce_allowed_at(outbound_time + wait_time);
#else
									interface.announce_allowed_at(outbound_time + wait_time);
#endif
								}
								else {
									should_transmit = false;
									if (interface.announce_queue().size() < Type::Reticulum::MAX_QUEUED_ANNOUNCES) {
										bool should_queue = true;
										for (auto& entry : interface.announce_queue()) {
											if (entry._destination == packet.destination_hash()) {
												uint64_t emission_timestamp = announce_emitted(packet);
												should_queue = false;
												if (emission_timestamp > entry._emitted) {
													entry._time = outbound_time;
													entry._hops = packet.hops();
													entry._emitted = emission_timestamp;
													entry._raw = packet.raw();
												}
												break;
											}
										}
										if (should_queue) {
											RNS::AnnounceEntry entry(
												packet.destination_hash(),
												outbound_time,
												packet.hops(),
												announce_emitted(packet),
												packet.raw()
											);

											queued_announces = (interface.announce_queue().size() > 0);
#if defined(INTERFACES_SET)
											const_cast<Interface&>(interface).add_announce(entry);
#else
											// CBA ACCUMULATES
											interface.add_announce(entry);
#endif

											if (!queued_announces) {
												double wait_time = std::max(interface.announce_allowed_at() - OS::time(), (double)0);

												// CBA TODO THREAD?

												if (wait_time < 1000) {
													TRACE("Added announce to queue (height " + std::to_string(interface.announce_queue().size()) + ") on " + interface.toString() + " for processing in " + std::to_string((int)wait_time) + " ms");
												}
												else {
													TRACE("Added announce to queue (height " + std::to_string(interface.announce_queue().size()) + ") on " + interface.toString() + " for processing in " + std::to_string(OS::round(wait_time/1000,1)) + " s");
												}
											}
											else {
												double wait_time = std::max(interface.announce_allowed_at() - OS::time(), (double)0);
												if (wait_time < 1000) {
													TRACE("Added announce to queue (height " + std::to_string(interface.announce_queue().size()) + ") on " + interface.toString() + " for processing in " + std::to_string((int)wait_time) + " ms");
												}
												else {
													TRACE("Added announce to queue (height " + std::to_string(interface.announce_queue().size()) + ") on " + interface.toString() + " for processing in " + std::to_string(OS::round(wait_time/1000,1)) + " s");
												}
											}
										}
									}
									else {
									}
								}
							}
							else {
							}
						}
					}
#endif // FIREWALL_MODE — announce gating
				}
						
				if (should_transmit) {
					TRACE("Transport::outbound: Packet transmission allowed");
					if (packet.packet_type() == Type::Packet::ANNOUNCE) {
						DEBUG("DIAG: TX-OUT announce dest=" + packet.destination_hash().toHex().substr(0,8) + " on " + interface.toString());
					}
					if (!stored_hash) {
						// CBA ACCUMULATES
						_packet_hashlist.push_back(packet.packet_hash());
						stored_hash = true;
					}

					// TODO: Re-evaluate potential for blocking
					// def send_packet():
					//     Transport.transmit(interface, packet.raw)
					// thread = threading.Thread(target=send_packet)
					// thread.daemon = True
					// thread.start()

#if defined(INTERFACES_SET)
					transmit(const_cast<Interface&>(interface), packet.raw(), _outbound_far || (packet.packet_type() == Type::Packet::ANNOUNCE && packet.hops() > 1));
#else
					transmit(interface, packet.raw(), _outbound_far || (packet.packet_type() == Type::Packet::ANNOUNCE && packet.hops() > 1));
#endif
					sent = true;
				}
				else {
					TRACE("Transport::outbound: Packet transmission refused");
					if (packet.packet_type() == Type::Packet::ANNOUNCE) {
						DEBUG("DIAG: TX-REFUSED announce dest=" + packet.destination_hash().toHex().substr(0,8) + " refused on " + interface.toString());
					}
				}
			}
		}
	}

	if (sent) {
		packet.sent(true);
		packet.sent_at(OS::time());

		// Don't generate receipt if it has been explicitly disabled
		if (packet.create_receipt() &&
			// Only generate receipts for DATA packets
			packet.packet_type() == Type::Packet::DATA &&
			// Don't generate receipts for PLAIN destinations
			packet.destination().type() != Type::Destination::PLAIN &&
			// Don't generate receipts for link-related packets
			!(packet.context() >= Type::Packet::KEEPALIVE && packet.context() <= Type::Packet::LRPROOF) &&
			// Don't generate receipts for resource packets
			!(packet.context() >= Type::Packet::RESOURCE && packet.context() <= Type::Packet::RESOURCE_RCL)) {

			PacketReceipt receipt(packet);
			packet.receipt(receipt);
			// CBA ACCUMULATES
			_receipts.push_back(receipt);
		}
		
		cache_packet(packet);
	}

	return sent;
}

/*static*/ bool Transport::packet_filter(const Packet& packet) {
	// A packet in transport that names another transport node as its next
	// hop is that node's to pass on, and nothing here: as in Reticulum, it
	// is dropped before the duplicate filter sees it. On LoRa a node hears
	// such a packet on its way to a relay, and then the same packet, with
	// the same hash, from the relay. The first copy went into the filter,
	// though the node did nothing else with it, and the relay's copy, the
	// one meant for this node, was dropped as a duplicate: no link request
	// through a relay reached a node that also heard its sender
	// (RETICULUM_BEHAVIOUR.md §3).
	if (packet.transport_id() && packet.packet_type() != Type::Packet::ANNOUNCE
	    && (!_identity || packet.transport_id() != _identity.hash())) {
		return false;
	}

	// TODO: Think long and hard about this.
	// Is it even strictly necessary with the current
	// transport rules?
	if (packet.context() == Type::Packet::KEEPALIVE) {
		return true;
	}
	if (packet.context() == Type::Packet::RESOURCE_REQ) {
		return true;
	}
	if (packet.context() == Type::Packet::RESOURCE_PRF) {
		return true;
	}
	if (packet.context() == Type::Packet::RESOURCE) {
		return true;
	}
	if (packet.context() == Type::Packet::CACHE_REQUEST) {
		return true;
	}
	if (packet.context() == Type::Packet::CHANNEL) {
		return true;
	}

	if (packet.destination_type() == Type::Destination::PLAIN) {
		if (packet.packet_type() != Type::Packet::ANNOUNCE) {
			if (packet.hops() > 1) {
				DEBUG("Dropped PLAIN packet " + packet.packet_hash().toHex() + " with " + std::to_string(packet.hops()) + " hops");
				return false;
			}
			else {
				return true;
			}
		}
		else {
			DEBUG("Dropped invalid PLAIN announce packet");
			return false;
		}
	}

	if (packet.destination_type() == Type::Destination::GROUP) {
		if (packet.packet_type() != Type::Packet::ANNOUNCE) {
			if (packet.hops() > 1) {
				DEBUG("Dropped GROUP packet " + packet.packet_hash().toHex() + " with " + std::to_string(packet.hops()) + " hops");
				return false;
			}
			else {
				return true;
			}
		}
		else {
			DEBUG("Dropped invalid GROUP announce packet");
			return false;
		}
	}

	if (std::find(_packet_hashlist.begin(), _packet_hashlist.end(), packet.packet_hash()) == _packet_hashlist.end()) {
		TRACE("Transport::packet_filter: packet not previously seen");
		return true;
	}
	else {
		if (packet.packet_type() == Type::Packet::ANNOUNCE) {
			if (packet.destination_type() == Type::Destination::SINGLE) {
				TRACE("Transport::packet_filter: packet previously seen but is SINGLE ANNOUNCE");
				return true;
			}
			else {
				DEBUG("Dropped invalid announce packet");
				return false;
			}
		}
	}

	++_activity.duplicates_dropped;
	DEBUG("FILTERED duplicate packet " + packet.packet_hash().toHex().substr(0,8) + " dest=" + packet.destination_hash().toHex().substr(0,8) + " type=" + std::to_string(packet.packet_type()) + " ctx=" + std::to_string(packet.context()));
	DEBUG("DIAG: FILTERED dup dest=" + packet.destination_hash().toHex().substr(0,8) + " type=" + std::to_string(packet.packet_type()));
	return false;
}

/*static*/ void Transport::inbound(const Bytes& raw_in, const Interface& interface /*= {Type::NONE}*/) {
	TRACEF("Transport::inbound: received %d bytes", raw_in.size());
	++_packets_received;

	// Heap telemetry: snapshot at entry
	size_t _heap_at_entry = OS::heap_available();
	// CBA
	if (_callbacks._receive_packet) {
		try {
			_callbacks._receive_packet(raw_in, interface);
		}
		catch (std::exception& e) {
			DEBUG("Error while executing receive packet callback. The contained exception was: " + std::string(e.what()));
		}
	}

	// Raw data for IFAC processing. Without IFAC it is a second handle on
	// raw_in's bytes, not a copy of them: the hop count written into the
	// packet's raw below lands in raw_in too. The TCP server's echo check
	// counts on that (TcpInterface.h, send_outgoing): a link packet passed
	// on over the interface it came from matches the frame received only
	// with the hop counted. Ingress control holds a copy of raw_in with the
	// hop byte put back (hop_byte_in).
	Bytes raw = raw_in;
	const uint8_t hop_byte_in = raw_in.size() > 1 ? raw_in.data()[1] : 0;

	// If interface access codes are enabled,
	// we must authenticate each packet.
	if (raw.size() > 2) {
		if (interface && interface.ifac_identity()) {
			// Check that IFAC flag is set
			if ((raw[0] & 0x80) == 0x80) {
				if (raw.size() > (size_t)(2 + interface.ifac_size())) {
					// Extract IFAC
					Bytes ifac = raw.mid(2, interface.ifac_size());

					// Generate mask
					Bytes mask = Cryptography::hkdf(
						raw.size(),
						ifac,
						interface.ifac_key()
					);

					// Unmask payload
					Bytes unmasked_raw;
					for (size_t i = 0; i < raw.size(); i++) {
						if (i <= 1 || i > (size_t)(interface.ifac_size() + 1)) {
							// Unmask header bytes and payload
							unmasked_raw.append((uint8_t)(raw[i] ^ mask[i]));
						}
						else {
							// Don't unmask IFAC itself
							unmasked_raw.append(raw[i]);
						}
					}
					raw = unmasked_raw;

					// Unset IFAC flag
					uint8_t new_header0 = raw[0] & 0x7F;
					uint8_t new_header1 = raw[1];

					// Re-assemble packet without IFAC bytes
					Bytes new_raw;
					new_raw.append(new_header0);
					new_raw.append(new_header1);
					new_raw.append(raw.mid(2 + interface.ifac_size()));

					// Calculate expected IFAC
					Bytes expected_signature = interface.ifac_id().sign(new_raw);
					Bytes expected_ifac = expected_signature.right(interface.ifac_size());

					// Check it
					if (ifac == expected_ifac) {
						raw = new_raw;
					}
					else {
						TRACE("Transport::inbound: IFAC authentication failed, dropping packet");
						return;
					}
				}
				else {
					TRACE("Transport::inbound: packet too short for IFAC, dropping");
					return;
				}
			}
			else {
				// If the IFAC flag is not set, but should be, drop the packet
				TRACE("Transport::inbound: IFAC required but flag not set, dropping packet");
				return;
			}
		}
		else {
			// If the interface does not have IFAC enabled,
			// check the received packet IFAC flag.
			if ((raw[0] & 0x80) == 0x80) {
				// If the flag is set, drop the packet
				TRACE("Transport::inbound: IFAC flag set but interface has no IFAC, dropping packet");
				return;
			}
		}
	}
	else {
		return;
	}

	while (_jobs_running) {
		TRACE("Transport::inbound: sleeping...");
		OS::sleep(0.0005);
	}

	if (!_identity) {
		WARNING("Transport::inbound: No identity!");
		return;
	}

	JobsLock jobs_lock;

	Packet packet(RNS::Destination(RNS::Type::NONE), raw);
	if (!packet.unpack()) {
		WARNING("Transport::inbound: Packet unpack failed!");
		return;
	}
#ifndef NDEBUG
	TRACE("Transport::inbound: packet: " + packet.debugString());
#endif

	TRACE("Transport::inbound: destination=" + packet.destination_hash().toHex() + " hops=" + std::to_string(packet.hops()));

	packet.receiving_interface(interface);
	// hops is one byte: 255 + 1 wrapped to 0, and the packet looked like it
	// came from a direct neighbour (an announce became the best path and was
	// rebroadcast as the node's own, past the LoRa announce cap). Python's
	// hops never wrap; nothing legitimate arrives after 255 hops.
	if (packet.hops() == 0xFF) {
		DEBUG("Transport::inbound: packet with 255 hops dropped");
		return;
	}
	packet.hops(packet.hops() + 1);
	// Telemetry: every announce that comes in, once (one let in after being
	// held was counted when it came).
	if (packet.packet_type() == Type::Packet::ANNOUNCE && !releasing_held_announce) { ++_activity.announces_received; }

	// Announce size, as Reticulum 1.6.1 has it (Transport.inbound): over the
	// MTU, or with header 1 and no room left for the transport id a transport
	// node adds when it passes the announce on, it is a protocol violation.
	if (packet.packet_type() == Type::Packet::ANNOUNCE) {
		if (raw.size() > Type::Reticulum::MTU) { return; }
		if (packet.header_type() == Type::Packet::HEADER_1 &&
		    Type::Reticulum::MTU - raw.size() < Type::Reticulum::TRUNCATED_HASHLENGTH/8) { return; }
	}

	// Distance limit (RETICULUM_BEHAVIOUR.md §10): an announce from farther
	// than path_table_max_hops(), heard on LoRa or another LAN-side
	// interface, is dropped on arrival unless its destination has a route
	// already or a path request is waiting for it. On a busy LoRa network
	// nine in ten new destinations are 5 or 6 hops away and most are heard
	// once; taking them turned the path table over every few hours, and the
	// firewall's whitelists, which every LAN packet's addresses go into,
	// within the hour. Nothing is kept for them: no route, identity or
	// whitelist entry, no rebroadcast, and no signature check. A backbone's
	// announces are let through by the firewall for whitelisted destinations
	// only, and are not limited.
	// Announce type filter (RETICULUM_BEHAVIOUR.md §15), before anything is
	// kept for the announce or its signature is checked.
	if (packet.packet_type() == Type::Packet::ANNOUNCE && (!_ignored_types.empty() || _required_types_only)) {
		const size_t key_bytes = Type::Identity::KEYSIZE/8;
		const size_t name_bytes = Type::Identity::NAME_HASH_LENGTH/8;
		if (packet.data().size() >= key_bytes + name_bytes) {
			const Bytes type = packet.data().mid(key_bytes, name_bytes);
			bool keep = std::find(_ignored_types.begin(), _ignored_types.end(), type) == _ignored_types.end();
			if (keep && _required_types_only) {
				// A device directly on one of the node's own (LAN-side)
				// interfaces is always heard.
				const bool own_device = packet.hops() == 1 && packet.receiving_interface()
				    && !is_backbone_interface(packet.receiving_interface());
				keep = own_device || std::find(_allowed_types.begin(), _allowed_types.end(), type) != _allowed_types.end();
			}
			if (!keep) {
				if (_announces_type_filtered++ % 64 == 0) {
					NOTICEF("[TYPE] announce of type %s for %s not taken, %u so far", type.toHex().c_str(),
					        packet.destination_hash().toHex().substr(0,8).c_str(), (unsigned)_announces_type_filtered);
				}
				return;
			}
		}
	}

	if (packet.packet_type() == Type::Packet::ANNOUNCE && packet.hops() > _path_table_max_hops
	    && packet.receiving_interface() && !is_backbone_interface(packet.receiving_interface())
	    && _destination_table.find(packet.destination_hash()) == _destination_table.end()) {
		const Bytes& announced = packet.destination_hash();
		bool awaited =
			std::any_of(_path_requests.begin(), _path_requests.end(),
			            [&](const std::pair<Bytes, double>& request) { return request.first == announced; }) ||
			std::any_of(_discovery_path_requests.begin(), _discovery_path_requests.end(),
			            [&](const std::pair<Bytes, PathRequestEntry>& request) { return request.first == announced; });
		if (!awaited) {
			if (_far_announces_refused++ % 256 == 0) {
				NOTICEF("[PATH-FAR] announces from more than %u hops not taken, %u so far",
				        (unsigned)_path_table_max_hops, (unsigned)_far_announces_refused);
			}
			++_paths_refused;
			return;
		}
	}

	// Helper: determine destination zone from path table / local dests
	auto dest_zone = [&](const Bytes& hash) -> const char* {
		if (!hash) return "?";
		// Check local registered destinations
#if defined(DESTINATIONS_MAP)
		if (_destinations.find(hash) != _destinations.end()) return "LAN";
#elif defined(DESTINATIONS_SET)
		for (auto& d : _destinations) { if (d.hash() == hash) return "LAN"; }
#endif
		// Check control hashes
		if (_control_hashes.find(hash) != _control_hashes.end()) return "CTL";
		// Check path table
		if (has_path(hash)) {
			const PathEntry* entry = select_path(hash);
			if (entry) {
				Interface iface = find_interface_from_hash(entry->receiving_interface);
				if (iface && iface.is_backbone()) return "WAN";
				return "LAN";
			}
		}
		return "?";
	};

// TODO
	//if (packet_filter(packet)) {
	// CBA
	bool accept = true;
	if (_callbacks._filter_packet) {
		try {
			accept = _callbacks._filter_packet(packet);
		}
		catch (std::exception& e) {
			DEBUG("Error while executing filter packet callback. The contained exception was: " + std::string(e.what()));
		}
	}
	if (accept) {
		accept = packet_filter(packet);
	}
	if (accept) {
		TRACE("Transport::inbound: Packet accepted by filter");

		// FIREWALL MODE: Comprehensive firewall for backbone traffic.
		//
		// Three rules:
		//   1. Addresses that touch local interfaces (RNode/LoRa, LocalTCP)
		//      get whitelisted on the backbone interface.
		//   2. Every packet referencing a whitelisted address — ALL identifiers
		//      in that packet also get whitelisted (link hashes, announces,
		//      requests, proofs, truncated hashes, transport IDs, EVERYTHING).
		//   3. Everything else gets blocked on the backbone interface.
		//
		//   4. TRANSITIVE WHITELIST: For every packet, extract ALL
		//      identifiable addresses. If ANY address is already in a
		//      whitelist, add ALL to the secondary whitelist. This covers
		//      link IDs, ratchet IDs, transport IDs, path request targets,
		//      and announce ratchets — in both directions.
#ifdef FIREWALL_MODE
		// Every packet must have come in on an interface: without one there
		// is no telling whether it is LAN or WAN traffic.
		if (!packet.receiving_interface()) {
			WARNING("Transport::inbound: packet without a receiving interface, dropped");
			return;
		}
		{
			bool is_backbone = is_backbone_interface(packet.receiving_interface());
			bool is_trusted_local = is_trusted_local_interface(packet.receiving_interface());

			// ── Extract all addresses from this packet ──────────
			// Two tiers:
			//   TIER 1 (seed + check): user-facing destinations —
			//     dest_hash, link_id, path_req_target, announce_ratchet.
			//     These get added to WL#2 on pass.
			//   A transport id (the relay a packet is addressed to) is
			//   neither: it used to permit a packet ("tier 2"), but no
			//   transport id is ever whitelisted, so it matched only when
			//   a sender chose a known address for it, and then the
			//   packet's destination was whitelisted (FIREWALL_ADDRESSES.md).
			auto wl_add = [&](const Bytes& addr, const char* tag) {
				if (!addr) return;
				if (_control_hashes.find(addr) != _control_hashes.end()) return;
				if (wl2_push(addr)) {
					NOTICE("WL#2 ADD - " + addr.toHex().substr(0,8) + " (from " + zone_tag(strcmp(tag,"backbone")==0) + ")");
				}
			};
			// A link in the link table passed this filter when it was
			// requested, and leaves the table when it goes stale, so its
			// id stays known however many addresses the LAN mentions since.
			// A link that ends at the node itself (to its LXMF address) is
			// in neither list nor in the link table: its request passed
			// because it named the node's address, and its packets name
			// only the link.
			auto wl_known = [&](const Bytes& addr) -> bool {
				return wl_touch(_firewall_local_addresses, addr)
				    || wl_touch(_firewall_mentioned_addresses, addr)
				    || _link_table.find(addr) != _link_table.end()
				    || std::any_of(_active_links.begin(), _active_links.end(), [&](const Link& link) {
					       return !link.initiator() && link.status() != Type::Link::CLOSED && link.link_id() == addr; });
			};

			// Tier 1: user-facing addresses (seeded + checked)
			std::vector<Bytes> addrs;
			addrs.push_back(packet.destination_hash());
			if (packet.packet_type() == Type::Packet::LINKREQUEST) {
				addrs.push_back(Link::link_id_from_lr_packet(packet));
			}
			// Path request: target destination in first 16 bytes of data
			if (_control_hashes.find(packet.destination_hash()) != _control_hashes.end()
			    && packet.data().size() >= Type::Identity::TRUNCATED_HASHLENGTH/8) {
				addrs.push_back(packet.data().left(Type::Identity::TRUNCATED_HASHLENGTH/8));
			}
			// Announce: extract ratchet ID (offset 84, 32 bytes, context_flag=FLAG_SET)
			if (packet.packet_type() == Type::Packet::ANNOUNCE
			    && packet.context_flag() == Type::Packet::FLAG_SET
			    && packet.data().size() >= 116) {
				Bytes ratchet_pubkey = packet.data().mid(84, 32);
				addrs.push_back(Identity::truncated_hash(ratchet_pubkey));
			}


			// Note: getTruncatedHash() is NOT included — it's a
			// per-packet content hash, not a node identity. It can
			// never match a whitelist entry and seeding it wastes a
			// WL#2 slot with garbage.

			// ── Transitive match: any of these addresses known? ──
			bool any_known = false;
			for (auto& a : addrs) {
				if (wl_known(a)) { any_known = true; break; }
			}

			if (is_backbone) {
				// === BACKBONE PACKET ===
				// Proofs answer traffic this node forwarded or sent: a link
				// in the link table (any_known covers those), a packet in
				// the reverse table, or one of our own receipts. Any other
				// WAN proof is dropped here like any other packet. (They
				// used to be exempt: an unrelated proof reached transport
				// processing and the packet hashlist, and its destination
				// was added to WL#2, so a WAN peer could churn the
				// whitelist with junk proofs.)
				bool answers_us = false;
				if (packet.packet_type() == Type::Packet::PROOF && !any_known) {
					answers_us = flatmap_find(_reverse_table, packet.destination_hash()) != _reverse_table.end()
					    || std::any_of(_receipts.begin(), _receipts.end(), [&](const PacketReceipt& r) {
						       return r.truncated_hash() == packet.destination_hash(); });
				}
				// Otherwise only allowed if at least one address in the
				// packet is already whitelisted (WL#1 or WL#2) or is an
				// active link. No other gates.
				// A tunnel synthesis is for this node itself and goes no
				// further: one is let in on each connection until one has
				// been taken (RETICULUM_BEHAVIOUR.md §14).
				const bool synthesis_for_us = packet.destination_hash() == _tunnel_synthesize_hash
				    && packet.packet_type() == Type::Packet::DATA
				    && !packet.receiving_interface().remote_transport();
				if (!any_known && !answers_us && !synthesis_for_us) {
					++_firewall_blocked;
					WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - WL-BLOCK hops=" + std::to_string(packet.hops()) + " sz=" + std::to_string(packet.raw().size()));
					return;
				}
				// Nothing new is seeded from the backbone: the addresses that
				// matched were refreshed above (wl_known), and the rest are
				// the sender's to choose. Seeding them (a ratchet read before
				// the announce's signature is checked, a link id the link
				// table already covers) let a backbone peer push out what the
				// LAN had asked for, 200 entries being the whole list.
				WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - WL-PASS hops=" + std::to_string(packet.hops()) + " sz=" + std::to_string(packet.raw().size()));
			}
			else if (is_trusted_local) {
				// === LOCAL DEVICE PACKET ===
				// Always whitelist ALL addresses from local packets.
				// LoRa and registered TCP server clients are trusted; their traffic seeds the
				// secondary whitelist for return traffic from WAN.
				for (auto& a : addrs) { wl_add(a, "local"); }
				WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - WL-PASS hops=" + std::to_string(packet.hops()) + " sz=" + std::to_string(packet.raw().size()));
			}
		}
#endif

		// Heap telemetry: snapshot after firewall filter (MUTED)
		// {
		// 	size_t _heap_after_firewall = OS::heap_available();
		// 	int _firewall_delta = (int)_heap_after_firewall - (int)_heap_at_entry;
		// 	if (_firewall_delta < -64) {
		// 		VERBOSEF("[HEAP-TEL] firewall: %d bytes (bma=%u phl=%u)", _firewall_delta, _firewall_mentioned_addresses.size(), _packet_hashlist.size());
		// 	}
		// }

		// The duplicate filter (RETICULUM_BEHAVIOUR.md §3). A packet on a link
		// this node carries goes in once link transport picks this node to
		// relay it, and a link request proof not at all here: over LoRa the
		// node may hear a copy before the one it is meant to relay.
		const bool on_a_link_here = _link_table.find(packet.destination_hash()) != _link_table.end();
		const bool link_request_proof =
			packet.packet_type() == Type::Packet::PROOF && packet.context() == Type::Packet::LRPROOF;
		if (!on_a_link_here && !link_request_proof) {
			// CBA ACCUMULATES
			_packet_hashlist.push_back(packet.packet_hash());
		}
		cache_packet(packet);

#ifdef FIREWALL_MODE
		// Log ALL non-announce packets arriving from local (non-backbone) interfaces
		if (!is_backbone_interface(packet.receiving_interface()) && packet.packet_type() != Type::Packet::ANNOUNCE) {
			WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LAN-IN hops=" + std::to_string(packet.hops()) + " sz=" + std::to_string(packet.raw().size()));
		}
		// Resource packet trace: log any resource-context packet entering inbound
		if (is_resource_ctx(packet.context())) {
			WLOG(packet, std::string(ctx_name(packet.context())) + " IN  hops=" + std::to_string(packet.hops()) + " sz=" + std::to_string(packet.raw().size()) + " dst=" + short_hash(packet.destination_hash()));
		}
#endif
		
		// Firewall mode: no local-client distinction. All devices are
		// either LAN (non-backbone) or WAN (backbone).
		const bool from_local_client = false;
		const bool for_local_client = false;
		const bool for_local_client_link = false;
		const bool proof_for_local_client = false;

		// Transport is always enabled in firewall mode
		const bool transport_active = true;

		// If packet is not destined for a local transport-specific destination
		if (_control_hashes.find(packet.destination_hash()) == _control_hashes.end()) {
			// PLAIN BROADCAST: delivered to all interfaces
			if (packet.destination_type() == Type::Destination::PLAIN && packet.transport_type() == Type::Transport::BROADCAST) {
#if defined(INTERFACES_SET)
				for (const Interface& interface : _interfaces) {
#elif defined(INTERFACES_LIST)
				for (Interface& interface : _interfaces) {
#elif defined(INTERFACES_MAP)
				for (auto& [hash, interface] : _interfaces) {
#endif
					if (interface != packet.receiving_interface()) {
						TRACE("Transport::inbound: Broadcasting packet on " + interface.toString());
#if defined(INTERFACES_SET)
						transmit(const_cast<Interface&>(interface), packet.raw());
#else
						transmit(interface, packet.raw());
#endif
					}
				}
			}
		}

		////////////////////////////////
		// TRANSPORT HANDLING
		////////////////////////////////

		// General transport handling (always active in firewall mode)
		{
			TRACE("Transport::inbound: Performing general transport handling");

			// If this is a cache request, and we can fullfill
			// it, do so and stop processing. Otherwise resume
			// normal processing.
			if (packet.context() == Type::Packet::CACHE_REQUEST) {
				if (cache_request_packet(packet)) {
					TRACE("Transport::inbound: Cached packet");
					return;
				}
			}

			// If the packet is in transport, check whether we
			// are the designated next hop, and process it
			// accordingly if we are.
			if (packet.transport_id() && packet.packet_type() != Type::Packet::ANNOUNCE) {
				TRACE("Transport::inbound: Packet is in transport...");
				if (packet.transport_id() == _identity.hash()) {
					TRACE("Transport::inbound: We are designated next-hop");
					if (has_path(packet.destination_hash())) {
						TRACE("Transport::inbound: Found next-hop path to destination");
						const PathEntry* entry = select_path_for(packet.destination_hash(), packet.receiving_interface());
						if (!entry) {
							TRACE("Got packet in transport, but selected path expired. Dropping packet.");
							return;
						}
						Bytes next_hop = entry->next_hop;
						uint8_t remaining_hops = entry->hops;
						
						// CBA RESERVE
						//Bytes new_raw;
						Bytes new_raw(512);
						if (remaining_hops > 1) {
							// Just increase hop count and transmit
							//new_raw  = packet.raw[0:1]
							new_raw << packet.raw().left(1);
							//new_raw += struct.pack("!B", packet.hops)
							new_raw << packet.hops();
							//new_raw += next_hop
							new_raw << next_hop;
							//new_raw += packet.raw[(RNS.Identity.TRUNCATED_HASHLENGTH//8)+2:]
							new_raw << packet.raw().mid((Type::Identity::TRUNCATED_HASHLENGTH/8)+2);
						}
						else if (remaining_hops == 1) {
							// Strip transport headers and transmit
							//new_flags = (RNS.Packet.HEADER_1) << 6 | (Transport.BROADCAST) << 4 | (packet.flags & 0b00001111)
							uint8_t new_flags = (Type::Packet::HEADER_1) << 6 | (Type::Transport::BROADCAST) << 4 | (packet.flags() & 0b00001111);
							//new_raw = struct.pack("!B", new_flags)
							new_raw << new_flags;
							//new_raw += struct.pack("!B", packet.hops)
							new_raw << packet.hops();
							//new_raw += packet.raw[(RNS.Identity.TRUNCATED_HASHLENGTH//8)+2:]
							new_raw << packet.raw().mid((Type::Identity::TRUNCATED_HASHLENGTH/8)+2);
						}
						else if (remaining_hops == 0) {
							// Just increase hop count and transmit
							//new_raw  = packet.raw[0:1]
							new_raw << packet.raw().left(1);
							//new_raw += struct.pack("!B", packet.hops)
							new_raw << packet.hops();
							//new_raw += packet.raw[2:]
							new_raw << packet.raw().mid(2);
						}

						Interface outbound_interface = find_interface_from_hash(entry->receiving_interface);

#ifdef FIREWALL_MODE
						// In firewall mode, never route a packet from backbone back to backbone.
						// The upstream server sent us this packet because we are the next hop,
						// so the destination must be on our local side.
						if (is_backbone_interface(packet.receiving_interface()) && is_backbone_interface(outbound_interface)) {
							// Path table incorrectly points to backbone. Skip forwarding.
						}
						else
#endif
						{
						if (packet.packet_type() == Type::Packet::LINKREQUEST) {
							TRACE("Transport::inbound: Packet is next-hop LINKREQUEST");
							double now = OS::time();
							double proof_timeout = Transport::extra_link_proof_timeout(packet.receiving_interface())
								+ now + Type::Link::ESTABLISHMENT_TIMEOUT_PER_HOP * std::max((uint8_t)1, remaining_hops);

							if (!fit_link_request_mtu(packet, outbound_interface, new_raw)) { return; }

							LinkEntry link_entry(
								now,
								next_hop,
								outbound_interface,
								remaining_hops,
								packet.receiving_interface(),
								packet.hops(),
								packet.destination_hash(),
								false,
								proof_timeout
							);
							if (!remember_link(Link::link_id_from_lr_packet(packet), link_entry)) { return; }
						}
						else {
							TRACE("Transport::inbound: Packet is next-hop other type");
							ReverseEntry reverse_entry(
								packet.receiving_interface(),
								outbound_interface,
								OS::time()
							);
							// CBA ACCUMULATES
							Bytes th = packet.getTruncatedHash();
							reverse_entry._origin_hops = packet.hops();
							remember_reverse(th, reverse_entry);
							// The proof of a LAN packet may come back from the
							// backbone. (A backbone packet's proof comes from the
							// LAN side, which passes anyway: seeding those let
							// each backbone packet add an entry.)
							if (!is_backbone_interface(packet.receiving_interface())) { wl2_push(th); }
						}
						TRACE("Transport::outbound: Sending packet to next hop...");
						WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - FWD: " + outbound_interface.toString() + " (" + zone_tag(is_backbone_interface(outbound_interface)) + ") transport hops=" + std::to_string(remaining_hops));
#if defined(INTERFACES_SET)
						transmit(const_cast<Interface&>(outbound_interface), new_raw, far_ends(packet.hops(), remaining_hops));
#else
						transmit(outbound_interface, new_raw, far_ends(packet.hops(), remaining_hops));
#endif
						++_activity.packets_relayed;
						// Update timestamp on the selected path entry
						{
							auto iter = _destination_table.find(packet.destination_hash());
							if (iter != _destination_table.end()) {
								for (auto& e : iter->second) {
									if (e.packet_hash == entry->packet_hash) {
										e.timestamp = OS::time();
										break;
									}
								}
							}
						}
						} // firewall mode else
					}
					else {
#ifdef FIREWALL_MODE
						// No path to destination. Link_ids are handled by the
						// link transport section below — only request a path
						// for locally-originated packets to unknown destinations.
						// Never for a packet on a link (RETICULUM_BEHAVIOUR.md §3).
						{
							bool from_backbone = is_backbone_interface(packet.receiving_interface());
							if (!from_backbone && packet.destination_type() != Type::Destination::LINK
							    && _link_table.find(packet.destination_hash()) == _link_table.end()) {
								WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - NO-PATH next-hop, requesting");
								request_path(packet.destination_hash(), packet.receiving_interface());
							}
						}
#else
						TRACE("Got packet in transport, but no known path to final destination " + packet.destination_hash().toHex() + ". Dropping packet.");
#endif
					}
				}
				else {
					TRACE("Transport::inbound: We are not designated next-hop so not transporting");
				}
			}
			else {
				TRACE("Transport::inbound: Either packet is announce or packet has no next-hop (possibly for a local destination)");
#ifdef FIREWALL_MODE
				// FIREWALL MODE: If this packet came from a local interface and we
				// have a path to the destination, wrap it with transport headers
				// and forward it through the backbone as the first transport hop.
				// Skip ANNOUNCE and PROOF packets — announces have their own handling,
				// and link proofs (LRPROOF) are handled by the LRPROOF transport code.
				// Also skip packets destined for locally-registered destinations
				// (e.g. path request handler) — those must be processed locally.
				bool is_local_destination = false;
#if defined(DESTINATIONS_MAP)
				is_local_destination = (_destinations.find(packet.destination_hash()) != _destinations.end());
#elif defined(DESTINATIONS_SET)
				for (auto& dest : _destinations) {
					if (dest.hash() == packet.destination_hash()) { is_local_destination = true; break; }
				}
#endif
				DEBUG("FWD-CHECK - FROM: " + packet.receiving_interface().toString() + " (" + zone_tag(is_backbone_interface(packet.receiving_interface())) + ") TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") " + (is_local_destination ? "LOCAL" : "FWD"));
				if (is_local_destination) {
					NOTICE("SKIP-FWD - TO: " + short_hash(packet.destination_hash()) + " is local dest");
				}
				// Proofs on established links are left to link transport below,
				// which sends them on the opposite interface to the one they
				// came in on (RETICULUM_BEHAVIOUR.md §3). A block here used to send them to
				// the link's outbound interface as well, whatever their
				// direction: a delivery proof from the destination went back
				// out where it came from, and one from the initiator went out
				// twice. On LoRa that doubled the airtime of every proof and
				// collided with the far end's next frame.
				if (!is_local_destination && packet.packet_type() != Type::Packet::ANNOUNCE && packet.packet_type() != Type::Packet::PROOF) {
					bool is_from_backbone = is_backbone_interface(packet.receiving_interface());
					if (!is_from_backbone) {
						const PathEntry* entry = select_path(packet.destination_hash());
						bool in_range = false;
						if (entry) {
							Interface outbound_interface = find_interface_from_hash(entry->receiving_interface);
							NOTICE("[" + std::string(pkt_type_name(packet.packet_type())) + "] - FROM: " + packet.receiving_interface().toString() + " (" + zone_tag(is_backbone_interface(packet.receiving_interface())) + ") - TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - FWD: " + (outbound_interface ? outbound_interface.toString() : "?") + " (" + (outbound_interface ? zone_tag(is_backbone_interface(outbound_interface)) : "?") + ") hops=" + std::to_string(entry->hops));
							if (!outbound_interface) {
								// Path entry references an interface that no longer exists
								// (e.g. after reboot with persistent path table).
								// Request a fresh path instead of crashing.
								DEBUG(" Saved path entry has stale interface hash — requesting fresh path");
								request_path(packet.destination_hash());
								return;
							}
							// A packet with no transport header names no next hop: its
							// sender reckons the destination in range, and the path
							// says so too when it leads back out of the interface the
							// packet came in on. Two LoRa devices talking directly
							// then had every packet, link request and link packet sent
							// again by this node (tests/bench_lora_neighbour.py).
							// Such a packet is not relayed at all (RETICULUM_BEHAVIOUR.md §3).
							if (outbound_interface == packet.receiving_interface()) {
								NOTICE("SKIP-FWD - TO: " + short_hash(packet.destination_hash()) + " is in range of its sender on " + outbound_interface.toString());
								in_range = true;
							}
						}
						if (entry && !in_range) {
							Interface outbound_interface = find_interface_from_hash(entry->receiving_interface);
							Bytes next_hop = entry->next_hop;
							uint8_t remaining_hops = entry->hops;

							// Build outgoing packet based on remaining hops,
							// mirroring standard transport forwarding logic.
							Bytes new_raw(512);
							if (remaining_hops > 1) {
								// Multi-hop: wrap with HEADER_2/TRANSPORT,
								// setting transport_id = next_hop (the next
								// transport node's identity hash from announce).
								uint8_t new_flags = (Type::Packet::HEADER_2) << 6
									| (Type::Transport::TRANSPORT) << 4
									| (packet.flags() & 0b00001111);
								new_raw << new_flags;
								new_raw << packet.hops();
								new_raw << next_hop;          // insert transport_id
								new_raw << packet.raw().mid(2); // destination_hash + payload
							}
							else {
								// Single hop (remaining_hops <= 1): destination is
								// directly reachable. Send as HEADER_1/BROADCAST
								// (no transport header), matching standard transport
								// behaviour for final-hop delivery.
								uint8_t new_flags = (Type::Packet::HEADER_1) << 6
									| (Type::Transport::BROADCAST) << 4
									| (packet.flags() & 0b00001111);
								new_raw << new_flags;
								new_raw << packet.hops();
								new_raw << packet.raw().mid(2); // destination_hash + payload
							}

							// Create link_table or reverse_table entry for return path
							if (packet.packet_type() == Type::Packet::LINKREQUEST) {
								double now = OS::time();
								double proof_timeout = Transport::extra_link_proof_timeout(packet.receiving_interface())
									+ now + Type::Link::ESTABLISHMENT_TIMEOUT_PER_HOP
									* std::max((uint8_t)1, remaining_hops);

								if (!fit_link_request_mtu(packet, outbound_interface, new_raw)) { return; }

								LinkEntry link_entry(
									now, next_hop, outbound_interface, remaining_hops,
									packet.receiving_interface(), packet.hops(),
									packet.destination_hash(), false, proof_timeout
								);
								if (!remember_link(Link::link_id_from_lr_packet(packet), link_entry)) { return; }
							}
							else {
								ReverseEntry reverse_entry(
									packet.receiving_interface(), outbound_interface, OS::time()
								);
								Bytes th = packet.getTruncatedHash();
								reverse_entry._origin_hops = packet.hops();
								remember_reverse(th, reverse_entry);
								// Whitelist the truncated hash so the return proof
								// from the backbone isn't blocked by the firewall.
								wl2_push(th);
							}

							DEBUG(" Forwarding local packet (" + std::to_string(remaining_hops) + " hops, " + std::to_string(new_raw.size()) + " bytes) to " + outbound_interface.toString() + " for " + packet.destination_hash().toHex());
							transmit(outbound_interface, new_raw, far_ends(packet.hops(), remaining_hops));
							++_activity.packets_relayed;
							// Update timestamp on selected path entry
							{
								auto iter = _destination_table.find(packet.destination_hash());
								if (iter != _destination_table.end()) {
									for (auto& e : iter->second) {
										if (e.packet_hash == entry->packet_hash) {
											e.timestamp = OS::time();
											break;
										}
									}
								}
							}
						}
						else if (!entry) {
							// Only request path if the destination is not a link_id
							// (link data packets are handled by link transport below,
							// not by standard transport path lookup). The link
							// table holds only the links this node relays: a
							// packet on a link that ends at this node, or on one
							// between others that the node merely hears, is on a
							// link all the same, and no announce ever answers a
							// request for a link's id. The node asked for one at
							// every such packet: on LoRa the request went out
							// just when the other end sent the link's next
							// packet, and behind a relay, where the two ends do
							// not hear each other, the two collided at the relay
							// (RETICULUM_BEHAVIOUR.md §3).
							if (packet.destination_type() != Type::Destination::LINK
							    && _link_table.find(packet.destination_hash()) == _link_table.end()) {
								WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - NO-PATH requesting");
								request_path(packet.destination_hash(), packet.receiving_interface());
							}
						}
					}
					else {
						// FIREWALL MODE REVERSE: Packet came from backbone,
						// check if destination is a local LoRa device and forward it.
						if (std::find(_firewall_local_addresses.begin(), _firewall_local_addresses.end(), packet.destination_hash()) != _firewall_local_addresses.end()) {
							const PathEntry* entry2 = select_path_for(packet.destination_hash(), packet.receiving_interface());
							if (entry2) {
								Bytes next_hop2 = entry2->next_hop;
								uint8_t remaining_hops2 = entry2->hops;
								Interface outbound_interface2 = find_interface_from_hash(entry2->receiving_interface);

								// Build properly routed packet based on remaining hops,
								// mirroring the standard transport forwarding logic.
								Bytes new_raw(512);
								if (remaining_hops2 > 1) {
									// Multi-hop: wrap with HEADER_2/TRANSPORT
									uint8_t new_flags = (Type::Packet::HEADER_2) << 6
										| (Type::Transport::TRANSPORT) << 4
										| (packet.flags() & 0b00001111);
									new_raw << new_flags;
									new_raw << packet.hops();
									new_raw << next_hop2;           // transport_id
									new_raw << packet.raw().mid(2); // destination_hash + payload
								}
								else {
									// Direct or single-hop: send as HEADER_1
									new_raw << packet.raw().left(1);
									new_raw << packet.hops();
									new_raw << packet.raw().mid(2);
								}

								// Create link_table or reverse_table entry for return traffic
								if (packet.packet_type() == Type::Packet::LINKREQUEST) {
									double now = OS::time();
									double proof_timeout = Transport::extra_link_proof_timeout(packet.receiving_interface())
										+ now + Type::Link::ESTABLISHMENT_TIMEOUT_PER_HOP
										* std::max((uint8_t)1, remaining_hops2);

									if (!fit_link_request_mtu(packet, outbound_interface2, new_raw)) { return; }

									LinkEntry link_entry(
										now, next_hop2, outbound_interface2, remaining_hops2,
										packet.receiving_interface(), packet.hops(),
										packet.destination_hash(), false, proof_timeout
									);
									if (!remember_link(Link::link_id_from_lr_packet(packet), link_entry)) { return; }
									DEBUG(" Created link_table entry for backbone LINKREQUEST, link_id=" + Link::link_id_from_lr_packet(packet).toHex());
								}
								else {
									ReverseEntry reverse_entry(
										packet.receiving_interface(), outbound_interface2, OS::time()
									);
									reverse_entry._origin_hops = packet.hops();
									remember_reverse(packet.getTruncatedHash(), reverse_entry);
								}

								DEBUG(" Forwarding backbone packet (" + std::to_string(remaining_hops2) + " hops) to local device for " + packet.destination_hash().toHex() + " via " + outbound_interface2.toString());
								transmit(outbound_interface2, new_raw, far_ends(packet.hops(), remaining_hops2));
								++_activity.packets_relayed;
								// Update timestamp on selected path entry
								{
									auto iter = _destination_table.find(packet.destination_hash());
									if (iter != _destination_table.end()) {
										for (auto& e : iter->second) {
											if (e.packet_hash == entry2->packet_hash) {
												e.timestamp = OS::time();
												break;
											}
										}
									}
								}
							}
						}
					}
				}
#endif
			}

			// Link transport handling. Directs packets according
			// to entries in the link tables
			if (packet.packet_type() != Type::Packet::ANNOUNCE && packet.packet_type() != Type::Packet::LINKREQUEST && packet.context() != Type::Packet::LRPROOF) {
				TRACE("Transport::inbound: Checking if packet is meant for link transport...");
				auto link_iter = _link_table.find(packet.destination_hash());
				if (link_iter != _link_table.end()) {
					LinkEntry& link_entry = (*link_iter).second;
					// Per packet, so DEBUG: at the node's VERBOSE level these lines and FWD-CHECK took
					// ~5 of the ~7 ms each forwarded packet cost with a USB host reading (on_log flushes each line).
					DEBUG("LINK-XPORT: pkt " + packet.destination_hash().toHex().substr(0,8) + " type=" + std::to_string(packet.packet_type()) + " ctx=" + std::to_string(packet.context()) + " hops=" + std::to_string(packet.hops()) + " from=" + packet.receiving_interface().toString() + " sz=" + std::to_string(packet.raw().size()));
					DEBUG("LINK-XPORT: entry hops=" + std::to_string(link_entry._hops) + " rem=" + std::to_string(link_entry._remaining_hops) + " recv=" + link_entry._receiving_interface.toString() + " out=" + link_entry._outbound_interface.toString() + " val=" + std::to_string(link_entry._validated));
					// If receiving and outbound interface is
					// the same for this link, direction doesn't
					// matter, and we simply send the packet on.
					Interface outbound_interface({Type::NONE});
					if (link_entry._outbound_interface == link_entry._receiving_interface) {
						// But check that taken hops matches one
						// of the expectede values.
						if (packet.hops() == link_entry._remaining_hops || packet.hops() == link_entry._hops) {
							TRACE("Transport::inbound: Link inbound/outbound interfaes are same, transporting on same interface");
							outbound_interface = link_entry._outbound_interface;
						}
					}
					else {
						// If interfaces differ, we transmit on
						// the opposite interface of what the
						// packet was received on.
						if (packet.receiving_interface() == link_entry._outbound_interface) {
							// Reverse direction (from destination back toward initiator).
							// Relayed only on an exact hop-count match (RETICULUM_BEHAVIOUR.md §3).
							
							
							if (packet.hops() == link_entry._remaining_hops) {
								outbound_interface = link_entry._receiving_interface;
							}
							else {
								NOTICE("LINK-XPORT: HOP MISMATCH (from outbound) pkt.hops=" + std::to_string(packet.hops()) + " expected=" + std::to_string(link_entry._remaining_hops));
								if (is_resource_ctx(packet.context())) {
									WLOG(packet, std::string(ctx_name(packet.context())) + " HOP-MISMATCH rev pkt.hops=" + std::to_string(packet.hops()) + " expected=" + std::to_string(link_entry._remaining_hops));
								}
							}
						}
						else if (packet.receiving_interface() == link_entry._receiving_interface) {
							// Also check that expected hop count matches
							if (packet.hops() == link_entry._hops) {
								outbound_interface = link_entry._outbound_interface;
							}
							else {
								NOTICE("LINK-XPORT: HOP MISMATCH (from receiving) pkt.hops=" + std::to_string(packet.hops()) + " expected=" + std::to_string(link_entry._hops));
								if (is_resource_ctx(packet.context())) {
									WLOG(packet, std::string(ctx_name(packet.context())) + " HOP-MISMATCH fwd pkt.hops=" + std::to_string(packet.hops()) + " expected=" + std::to_string(link_entry._hops));
								}
							}
						}
						else {
							NOTICE("LINK-XPORT: IFACE MISMATCH recv=" + packet.receiving_interface().toString() + " entry_recv=" + link_entry._receiving_interface.toString() + " entry_out=" + link_entry._outbound_interface.toString());
						}
					}

					if (outbound_interface) {
						DEBUG("LINK-XPORT: FWD to " + outbound_interface.toString());
						if (is_resource_ctx(packet.context())) {
							WLOG(packet, std::string(ctx_name(packet.context())) + " FWD to " + outbound_interface.toString() + " (" + zone_tag(is_backbone_interface(outbound_interface)) + ")");
						}
						// This node relays it, so now it goes into the
						// duplicate filter (RETICULUM_BEHAVIOUR.md §3).
						_packet_hashlist.push_back(packet.packet_hash());
						// CBA RESERVE
						//Bytes new_raw;
						Bytes new_raw(512);
						//new_raw = packet.raw[0:1]
						new_raw << packet.raw().left(1);
						//new_raw += struct.pack("!B", packet.hops)
						new_raw << packet.hops();
						//new_raw += packet.raw[2:]
						new_raw << packet.raw().mid(2);
						transmit(outbound_interface, new_raw, far_ends(link_entry._hops, link_entry._remaining_hops));
						++_activity.packets_relayed;
						link_entry._timestamp = OS::time();
					}
					else {
						NOTICE("LINK-XPORT: DROPPED (no outbound interface resolved)");
					}
				}
				else {
					NOTICE("LINK-XPORT: dest " + packet.destination_hash().toHex().substr(0,8) + " NOT in link_table (size=" + std::to_string(_link_table.size()) + ")");
					if (is_resource_ctx(packet.context())) {
						WLOG(packet, std::string(ctx_name(packet.context())) + " NO-LINKTABLE (size=" + std::to_string(_link_table.size()) + ")");
					}
				}
			}
		}

		////////////////////////////////
		// LOCAL HANDLING
		////////////////////////////////

		// Announce handling. Handles logic related to incoming
		// announces, queueing rebroadcasts of these, and removal
		// of queued announce rebroadcasts once handed to the next node.
		if (packet.packet_type() == Type::Packet::ANNOUNCE) {
			TRACE("Transport::inbound: Packet is ANNOUNCE");
			DEBUG("DIAG: ANNOUNCE-IN dest=" + packet.destination_hash().toHex().substr(0,8) + " iface=" + packet.receiving_interface().toString() + " hops=" + std::to_string(packet.hops()));

			// RETICULUM_BEHAVIOUR.md §8, "Requiring stamps". Before ingress
			// control and the signature: two blocks of SHA-256 settle it.
			if (_require_stamps && !NetStamp::announce_stamp_valid(packet.destination_hash().data(), packet.data().data(), packet.data().size(),
			                                                        packet.context_flag() == Type::Packet::FLAG_SET, _announce_cost)) {
				++_activity.announces_stamp_rejected;
				if (_unstamped_dropped++ % 64 == 0) {
					NOTICE("STAMP-DROP - announce of " + packet.destination_hash().toHex().substr(0,8) + " from " + packet.receiving_interface().toString()
						+ " (" + std::to_string(_unstamped_dropped) + " dropped for their stamp so far)");
				}
				return;
			}

			// Ingress control (RETICULUM_BEHAVIOUR.md §1): an announce for a
			// destination not in the path table, and that no path request is
			// waiting for, is held while its source floods. Every arrival
			// counts, before its signature is checked: checking signatures is
			// the work a flood makes an ESP32 do. The announce is held as it
			// arrived, IFAC and all, so it is checked in full when let in: a
			// copy of raw_in with the hop byte it came with. raw_in's own was
			// raised with the packet's; held so, the announce came back a
			// hop farther.
			if (interface && !releasing_held_announce) {
				Interface receiving = interface;
				receiving.announce_arrived();
				const Bytes& announced = packet.destination_hash();
				bool awaited =
					std::any_of(_path_requests.begin(), _path_requests.end(),
					            [&](const std::pair<Bytes, double>& request) { return request.first == announced; }) ||
					std::any_of(_discovery_path_requests.begin(), _discovery_path_requests.end(),
					            [&](const std::pair<Bytes, PathRequestEntry>& request) { return request.first == announced; });
				if (_destination_table.find(announced) == _destination_table.end() && !awaited
				    && receiving.holding_new_announces()) {
					size_t total_limit = OS::heap_in_psram() ? IngressGate::HOLD_LIMIT_ALL : IngressGate::HOLD_LIMIT_ALL_SMALL;
					bool room_overall = ingress_held_count() < total_limit;
					Bytes as_arrived(raw_in.data(), raw_in.size());
					as_arrived[1] = hop_byte_in;
					if (!receiving.hold_new_announce(announced, as_arrived, packet.hops(), room_overall)) {
						if (ingress_dropped++ == 0) {
							NOTICEF("[INGRESS] %s: held announces full (%u held in total), dropping; counted as ic_drop",
							        receiving.toString().c_str(), (unsigned)ingress_held_count());
						}
					}
					return;
				}
			}

			Bytes received_from;
#if defined(DESTINATIONS_SET)
			//Destination local_destination({Type::NONE});
			bool found_local = false;
			for (auto& destination : _destinations) {
				if (destination.hash() == packet.destination_hash()) {
					//local_destination = destination;
					found_local = true;
					break;
				}
			}
            //if local_destination == None and RNS.Identity.validate_announce(packet): 
			//if (!local_destination && Identity::validate_announce(packet)) {
			if (!found_local && Identity::validate_announce(packet)) {
#elif defined(DESTINATIONS_MAP)
			auto iter = _destinations.find(packet.destination_hash());
			if (iter == _destinations.end() && Identity::validate_announce(packet)) {
#endif
				TRACE("Transport::inbound: Packet is announce for non-local destination, processing...");
				// Heard by a radio: its signature is good, and whether it is
				// news is for the path table below to say.
				if (_callbacks._radio_announce && interface && interface.radio_signal().medium != RadioSignal::NONE) {
					try {
						_callbacks._radio_announce(packet, interface.radio_signal());
					}
					catch (std::exception& e) {
						DEBUG("Error while executing radio announce callback. The contained exception was: " + std::string(e.what()));
					}
				}
#ifdef FIREWALL_MODE
				// A valid announce received from LoRa or the local TCP server proves
				// that destination is locally reachable. Record it before replay/path
				// dedup, since the same announce may already have arrived via WAN.
				if (is_trusted_local_interface(packet.receiving_interface())) {
					wl1_push(packet.destination_hash());
					NOTICE("WL#1 ADD - " + packet.destination_hash().toHex().substr(0,8) + " (from LAN)");
				}
#endif
				if (packet.transport_id()) {
					received_from = packet.transport_id();
					
					// Check if this is a next retransmission from
					// another node. If it is, we're removing the
					// announce in question from our pending table
					if (Reticulum::transport_enabled() && _announce_table.count(packet.destination_hash()) > 0) {
						//AnnounceEntry& announce_entry = _announce_table[packet.destination_hash()];
						AnnounceEntry& announce_entry = (*_announce_table.find(packet.destination_hash())).second;

						// announce_entry refers into the table: once the entry
						// is erased it is not read again. Copies heard before
						// the node's own first send end nothing, as in
						// Reticulum: they count, and end the retry once it
						// has sent (RETICULUM_BEHAVIOUR.md §3).
						// Only a copy of the same announce counts: an older or
						// newer one for the destination says nothing of this
						// one. Reticulum counts any (F4 in reticulum-model:
						// an older announce passed on ended the retry of a
						// newer one, which a lost first send then cost).
						const bool same_announce = announce_entry._packet.data() == packet.data();
						bool erased = false;
						if (same_announce && (packet.hops() - 1) == announce_entry._hops) {
							DEBUG("Heard a local rebroadcast of announce for " + packet.destination_hash().toHex());
							announce_entry._local_rebroadcasts += 1;
							if (announce_entry._retries > 0 && announce_entry._local_rebroadcasts >= LOCAL_REBROADCASTS_MAX) {
								DEBUG("Max local rebroadcasts of announce for " + packet.destination_hash().toHex() + " reached, dropping announce from our table");
								_announce_table.erase(packet.destination_hash());
								erased = true;
							}
						}

						// Passed on by a node farther on before the retry is
						// due: the retry is not needed (Reticulum compares
						// with the retry's time; this compared with the
						// entry's creation, and never ended one).
						if (!erased && same_announce && (packet.hops() - 1) == (announce_entry._hops + 1) && announce_entry._retries > 0) {
							double now = OS::time();
							if (now < announce_entry._retransmit_timeout) {
								DEBUG("Rebroadcasted announce for " + packet.destination_hash().toHex() + " has been passed on to another node, no further tries needed");
								_announce_table.erase(packet.destination_hash());
							}
						}
					}
				}
				else {
					received_from = packet.destination_hash();
				}

				// Check if this announce should be inserted into
				// announce and destination tables
				bool should_add = false;

				// First, check that the announce is not for a destination
				// local to this system, and that hops are less than the max
				// CBA TODO determine why packet destination hash is being searched in destinations again since we entered this logic becuase it did not exist above
				//if (not any(packet.destination_hash == d.hash for d in Transport.destinations) and packet.hops < Transport.PATHFINDER_M+1):
#if defined(DESTINATIONS_SET)
				bool found_local = false;
				for (auto& destination : _destinations) {
					if (destination.hash() == packet.destination_hash()) {
						found_local = true;
						break;
					}
				}
				if (!found_local && packet.hops() < (PATHFINDER_M+1)) {
#elif defined(DESTINATIONS_MAP)
				auto iter = _destinations.find(packet.destination_hash());
				if (iter == _destinations.end() && packet.hops() < (PATHFINDER_M+1)) {
#endif
					// ── Multi-Path Path Table Insertion ──────────────────────
					// 2 leaf outcomes instead of 11: replay check only.
					// Announces taken coexist; select_path() picks at forwarding time.
					Bytes random_blob = packet.data().mid(Type::Identity::KEYSIZE/8 + Type::Identity::NAME_HASH_LENGTH/8, Type::Identity::RANDOM_HASH_LENGTH/8);

					// Step 1: Anti-replay via global blob set (the last
					// announces heard, for any destination).
					// Step 2: Reticulum's own check, per destination: a blob
					// heard before for it is a replay, and while it has a
					// live path an announce must be newer than the newest
					// heard (announce_is_fresh(); Transport.inbound, "Make
					// sure we haven't heard the random blob before, so
					// announces can't be replayed to forge paths").
					// The global set holds 16 blobs for all destinations, so
					// on a busy network an announce recorded minutes earlier passed it,
					// and its replay refreshed an old path as the newest.
					// As in Reticulum, a blob is remembered only for an
					// announce that is taken.
					// Step 3: the one exception. The node doubts its route
					// to this destination and has asked for the path
					// (doubt_path()): another neighbour's answer is taken
					// though its announce was heard before.
					// Step 4: the other. A broadcast of an announce heard so
					// far only as a path response is taken and passed on
					// (first_broadcast()).
					const bool doubt_answered = packet.context() == Type::Packet::PATH_RESPONSE
						&& answers_doubt(packet.destination_hash(), received_from, packet.receiving_interface().get_hash());
					if (doubt_answered) {
						should_add = true;
						AnnounceHistory& history = _announce_history[packet.destination_hash()];
						if (!history.has(random_blob)) { history.add(random_blob, announce_emitted(packet), false); }
						VERBOSEF("[PATH?] %s: its route was in doubt, a path response is taken", packet.destination_hash().toHex().substr(0,8).c_str());
					} else if (packet.context() != Type::Packet::PATH_RESPONSE
					           && first_broadcast(packet.destination_hash(), random_blob, announce_emitted(packet), packet.hops())) {
						should_add = true;
						VERBOSEF("[PATH+] %s: an announce heard as a path response is broadcast: taken and passed on", packet.destination_hash().toHex().substr(0,8).c_str());
					} else if (std::find(_global_blobs.begin(), _global_blobs.end(), random_blob) != _global_blobs.end()) {
						should_add = false;
					} else if (!announce_is_fresh(packet.destination_hash(), random_blob, announce_emitted(packet), packet.hops(),
					                              packet.context() != Type::Packet::PATH_RESPONSE)) {
						DEBUG("Announce for " + packet.destination_hash().toHex() + " heard before, or older than the newest heard: ignored");
						should_add = false;
					} else {
						should_add = true;
						_global_blobs.push_back(random_blob);
						// Cap global_blobs at MAX_GLOBAL_BLOBS (FIFO eviction)
						if (_global_blobs.size() > MAX_GLOBAL_BLOBS) {
							_global_blobs.erase(_global_blobs.begin());
						}
					}

					// NOTE: The backbone-mode announce echo blocking that was here
					// has been removed. The standard random_blob check above
					// already prevents echoes (same blob = same announce bounced
					// through backbone). Removing the backbone-mode blocking
					// allows:
					//  1. Local TCP clients to receive backbone announces for
					//     destinations that also have LoRa paths.
					//  2. The V3 destination table to contain the backbone path
					//     when it is equal-or-better, enabling correct transport
					//     routing for TCP client LINKREQUESTs.
					// LoRa-originated announces that arrive first will still be
					// preferred (equal hops = first-arrival wins via random_blob),
					// until the next re-announce cycle changes the path.

					if (should_add) {
						double now = OS::time();

						// Announce rate limiting (RETICULUM_BEHAVIOUR.md §13):
						// a destination announcing too often still gets its
						// path updated, but is not passed on. A path response
						// is for whoever asked and is never limited.
						bool rate_blocked = false;
						if (RNS_ANNOUNCE_RATE_TARGET > 0 && packet.context() != Type::Packet::PATH_RESPONSE) {
							if (_announce_rate_table.capacity() != _path_table_maxsize) {
								_announce_rate_table.capacity(_path_table_maxsize);
							}
							rate_blocked = _announce_rate_table.blocked(packet.destination_hash(), now);
							if (rate_blocked && _announces_rate_blocked++ % 64 == 0) {
								VERBOSEF("[RATE] %s announces more often than every %us: not passed on (%u so far)",
								         packet.destination_hash().toHex().substr(0,8).c_str(),
								         (unsigned)RNS_ANNOUNCE_RATE_TARGET, (unsigned)_announces_rate_blocked);
							}
						}
						uint8_t retries = 0;
						uint8_t announce_hops = packet.hops();
						uint8_t local_rebroadcasts = 0;
						bool block_rebroadcasts = false;
						Interface attached_interface = {Type::NONE};
						
						double retransmit_timeout = now + (Cryptography::random() * PATHFINDER_RW);

						double expires = now + path_time_for(packet.receiving_interface());

						// ── Multi-Path Insertion ────────────────────────────
						// 1. Build PathEntry from announce fields
						// 2. Dedup within dest by packet_hash
						// 3. Push front (newest-first), truncate to MAX_PATHS_PER_DEST

						TRACE("Caching packet " + packet.get_hash().toHex());
						if (RNS::Transport::cache_packet(packet, true)) {
							packet.cached(true);
						}
						TRACE("Adding destination " + packet.destination_hash().toHex() + " to path table");

						PathEntry new_entry(
							now,
							received_from,
							announce_hops,
							expires,
							packet.receiving_interface().get_hash(),
							packet.get_hash(),
							announce_emitted(packet)
						);

						// Telemetry: the route used before this one came, to
						// count a change of next hop (only counted).
						Bytes used_next_hop;
						Bytes used_interface;
						if (const PathEntry* used = select_path(packet.destination_hash())) {
							used_next_hop = used->next_hop;
							used_interface = used->receiving_interface;
						}

						auto& deque = _destination_table[packet.destination_hash()];
						bool is_new_dest = deque.empty();

						// A path response taken in doubt replaces the route in
						// doubt, as LXMF on Reticulum drops the path and takes
						// what answers. Its announce is often no newer than
						// that route's, which select_path() would go on
						// choosing. The route in doubt is kept aside until the
						// node knows whether the new one works (end_trial());
						// any other route taken ends a trial.
						flatmap_erase(_tried_paths, packet.destination_hash());
						if (doubt_answered) {
							auto doubted = flatmap_find(_doubted_paths, packet.destination_hash());
							if (doubted != _doubted_paths.end()) {
								const DoubtedPath route = doubted->second;
								TriedPath tried;
								tried.packet_hash = new_entry.packet_hash;
								tried.next_hop = new_entry.next_hop;
								tried.interface_hash = new_entry.receiving_interface;
								for (const PathEntry& e : deque) {
									if (e.next_hop == route.next_hop && e.receiving_interface == route.interface_hash) { tried.replaced.push_back(e); }
								}
								deque.erase(std::remove_if(deque.begin(), deque.end(),
									[&route](const PathEntry& e) {
										return e.next_hop == route.next_hop && e.receiving_interface == route.interface_hash;
									}), deque.end());
								if (!tried.replaced.empty()) {
									if (_tried_paths.size() >= MAX_DOUBTED_PATHS) { _tried_paths.erase(_tried_paths.begin()); }
									_tried_paths.push_back({packet.destination_hash(), tried});
								}
							}
						}

						// Remove any existing entry with the same packet_hash
						// (same announce), and one through the same neighbour
						// and interface from the same second: the broadcast
						// of an announce taken as a path response before
						// (first_broadcast()) is the same route.
						deque.erase(std::remove_if(deque.begin(), deque.end(),
							[&new_entry](const PathEntry& e) {
								return e.packet_hash == new_entry.packet_hash
									|| (e.emitted == new_entry.emitted && e.next_hop == new_entry.next_hop
									    && e.receiving_interface == new_entry.receiving_interface);
							}), deque.end());

						// Prepend newest entry
						deque.push_front(new_entry);
						// A route came: the doubt about this destination's
						// route is over, and the next heard announce is a
						// replay again.
						flatmap_erase(_doubted_paths, packet.destination_hash());

						// Cap at MAX_PATHS_PER_DEST: the route other than
						// the new one that is farthest and longest unheard
						// goes (path_staleness()), not simply the oldest, so
						// a near route is not pushed out by far ones.
						while (deque.size() > MAX_PATHS_PER_DEST) {
							auto stalest = std::max_element(deque.begin() + 1, deque.end(),
								[now](const PathEntry& a, const PathEntry& b) {
									double sa = path_staleness(now - a.timestamp, a.hops);
									double sb = path_staleness(now - b.timestamp, b.hops);
									return sa != sb ? sa < sb : a.timestamp > b.timestamp;
								});
							deque.erase(stalest);
						}

						if (used_next_hop || used_interface) {
							const PathEntry* using_now = select_path(packet.destination_hash());
							if (using_now && (using_now->next_hop != used_next_hop || using_now->receiving_interface != used_interface)) {
								++_activity.next_hop_changes;
							}
						}
						else {
							// No live route to it before this one.
							++_activity.paths_learned;
						}

						if (is_new_dest) {
							++_destinations_added;
							cull_path_table();
						}

						// ── Announce table insertion / retransmission ──────
						// In firewall mode, every announce (LAN or whitelisted WAN)
						// gets rebroadcast to all interfaces.  No DISCOVERY_ADD
						// dependency — announces propagate naturally.
#ifdef FIREWALL_MODE
						if (packet.context() != Type::Packet::PATH_RESPONSE) {
#else
						if (Reticulum::transport_enabled() && packet.context() != Type::Packet::PATH_RESPONSE) {
#endif
							if (rate_blocked) {
								DEBUG("Blocking rebroadcast of announce from " + packet.destination_hash().toHex() + " due to excessive announce rate");
							}
							else {
								// attached_interface stays NONE in firewall mode:
								// the announce will be broadcast to ALL interfaces,
								// not just the one it arrived on.
								AnnounceEntry announce_entry(
									now,
									retransmit_timeout,
									retries,
									received_from,
									announce_hops,
									packet,
									local_rebroadcasts,
									block_rebroadcasts,
									attached_interface
								);
								_announce_table.erase(packet.destination_hash());
								_announce_table.insert({packet.destination_hash(), announce_entry});
							}
						}

						DEBUG("Destination " + packet.destination_hash().toHex() + " is now " + std::to_string(announce_hops) + " hops away via " + received_from.toHex() + " on " + packet.receiving_interface().toString());

						// Anyone whose path request we forwarded gets the
						// answer now (RETICULUM_BEHAVIOUR.md §2).
						answer_forwarded_path_requests(packet);
						// One line per route taken: with the [PATH-] lines of
						// cull_path_table() it is the table's history.
						VERBOSEF("[PATH+] %s hops=%u %s %s", packet.destination_hash().toHex().substr(0,8).c_str(), (unsigned)announce_hops,
						         is_new_dest ? "new" : "again", is_backbone_interface(packet.receiving_interface()) ? "WAN" : "LAN");
						if (is_new_dest) { ++_paths_added; }

						//TRACE("Transport::inbound: Destination " + packet.destination_hash().toHex() + " has data: " + packet.data().toHex());
						//TRACE("Transport::inbound: Destination " + packet.destination_hash().toHex() + " has text: " + packet.data().toString());

// TODO
/*
						// If the receiving interface is a tunnel, we add the
						// announce to the tunnels table
						if (packet.receiving_interface().tunnel_id()) {
							tunnel_entry = Transport.tunnels[packet.receiving_interface.tunnel_id];
							paths = tunnel_entry[2];
							paths[packet.destination_hash] = destination_table_entry;
							expires = OS::time() + Transport::DESTINATION_TIMEOUT;
							tunnel_entry[3] = expires;
							DEBUG("Path to " + packet.destination_hash().toHex() + " associated with tunnel " + packet.receiving_interface().tunnel_id().toHex());
						}
*/

						// Call externally registered callbacks from apps
						// wanting to know when an announce arrives
						if (packet.context() != Type::Packet::PATH_RESPONSE) {
							TRACE("Transport::inbound: Not path response, sending to announce handler...");
							for (auto& handler : _announce_handlers) {
								TRACE("Transport::inbound: Checking filter of announce handler...");
								try {
									// Check that the announced destination matches
									// the handlers aspect filter
									bool execute_callback = false;
									Identity announce_identity(Identity::recall(packet.destination_hash()));
									if (handler->aspect_filter().empty()) {
										// If the handlers aspect filter is set to
										// None, we execute the callback in all cases
										execute_callback = true;
									}
									else {
										Bytes handler_expected_hash = Destination::hash_from_name_and_identity(handler->aspect_filter().c_str(), announce_identity);
										if (packet.destination_hash() == handler_expected_hash) {
											execute_callback = true;
										}
									}
									if (execute_callback) {
										// CBA TODO Why does app data come from recall instead of from this announce packet?
										handler->received_announce(
											packet.destination_hash(),
											announce_identity,
											Identity::recall_app_data(packet.destination_hash())
										);
									}
								}
								catch (std::exception& e) {
									ERROR("Error while processing external announce callback.");
									ERRORF("The contained exception was: %s", e.what());
								}
							}
						}
					}
				}
				else {
					TRACE("Transport::inbound: Packet is announce for local destination, not processing");
				}
			}
			else {
				TRACE("Transport::inbound: Packet is announce for local destination, not processing");
			}
		}

		// Handling for link requests to local destinations
		else if (packet.packet_type() == Type::Packet::LINKREQUEST) {
			WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LINKREQ-IN");
			if (!packet.transport_id() || packet.transport_id() == _identity.hash()) {
				TRACE("Transport::inbound: Checking if LINKREQUEST is for local destination");
#if defined(DESTINATIONS_SET)
				for (auto& destination : _destinations) {
					if (destination.hash() == packet.destination_hash() && destination.type() == packet.destination_type()) {
#elif defined(DESTINATIONS_MAP)
				auto iter = _destinations.find(packet.destination_hash());
				if (iter != _destinations.end()) {
					auto& destination = (*iter).second;
					if (destination.type() == packet.destination_type()) {
#endif
						TRACE("Transport::inbound: Found local destination for LINKREQUEST");
						// The link MTU asked for, no more than this interface
						// carries (an interface that does not set its MTU,
						// Reticulum's 500 bytes), as Reticulum's
						// Transport.inbound has it (upstream microReticulum
						// c6ad560). The link's proof confirms it.
						const uint16_t path_mtu = Link::mtu_from_lr_packet(packet);
						if (path_mtu > 0) {
							const Interface& arrived_on = packet.receiving_interface();
							const uint16_t nh_mtu = (arrived_on.AUTOCONFIGURE_MTU() || arrived_on.FIXED_MTU()) ? arrived_on.HW_MTU() : Type::Reticulum::MTU;
							const Bytes& data = packet.data();
							if (arrived_on.HW_MTU() == 0) {
								packet.data(data.left(data.size() - Type::Link::LINK_MTU_SIZE));
							}
							else if (nh_mtu < path_mtu) {
								try {
									packet.data(data.left(data.size() - Type::Link::LINK_MTU_SIZE) + Link::signalling_bytes(nh_mtu, Link::mode_from_lr_packet(packet)));
								}
								catch (std::exception& e) {
									DEBUGF("Dropping link request to local destination: %s", e.what());
									return;
								}
							}
						}
						packet.destination(destination);
#if defined(DESTINATIONS_SET)
						const_cast<Destination&>(destination).receive(packet);
#else
						destination.receive(packet);
#endif
					}
				}
				// Link requests to destinations that are not ours were already
				// forwarded above: by transport when addressed to us, or by the
				// firewall's FWD-CHECK when they came from the LAN without a
				// transport header. A firewall block here sent every such request
				// again, raw, to the path's interface (or the first backbone when
				// there was no path, where no transport node takes it) and
				// replaced the link entry forwarding had just made. Over LoRa the
				// second copy went out while the destination was sending its
				// link proof, and the proof was lost.
			}
		}
		
		// Handling for data packets to local destinations
		else if (packet.packet_type() == Type::Packet::DATA) {
			TRACE("Transport::inbound: Packet is DATA");
			if (packet.destination_type() == Type::Destination::LINK) {
				// Data is destined for a link
				TRACE("Transport::inbound: Packet is DATA for a LINK");
				std::set<Link> active_links(_active_links);
				for (auto& link : active_links) {
					if (link.link_id() == packet.destination_hash()) {
						if (link.attached_interface() == packet.receiving_interface()) {
							TRACE("Transport::inbound: Packet is DATA for an active LINK");
							packet.link(link);
							const_cast<Link&>(link).receive(packet);
						}
						else {
							// Not over the link's interface. As in Reticulum
							// (upstream microReticulum c6ad560), the packet
							// leaves the filter, so that it is still taken
							// when it comes over the link's interface: the
							// sender may have turned to another way after
							// sending on a failing one.
							auto seen = std::find(_packet_hashlist.begin(), _packet_hashlist.end(), packet.packet_hash());
							if (seen != _packet_hashlist.end()) {
								_packet_hashlist.erase(seen);
							}
						}
						break;
					}
				}
			}
			else {
				// Data is basic (not destined for a link)
#if defined(DESTINATIONS_SET)
				for (auto& destination : _destinations) {
					if (destination.hash() == packet.destination_hash() && destination.type() == packet.destination_type()) {
#elif defined(DESTINATIONS_MAP)
				auto iter = _destinations.find(packet.destination_hash());
				if (iter != _destinations.end()) {
					// Data is for a local destination
					WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LAN-DELIVER");
					auto& destination = (*iter).second;
					if (destination.type() == packet.destination_type()) {
						TRACE("Transport::inbound: Packet destination type " + std::to_string(packet.destination_type()) + " matched, processing");
#endif
						packet.destination(destination);
#if defined(DESTINATIONS_SET)
						const_cast<Destination&>(destination).receive(packet);
#else
						destination.receive(packet);
#endif

						if (destination.proof_strategy() == Type::Destination::PROVE_ALL) {
							packet.prove();
						}
						else if (destination.proof_strategy() == Type::Destination::PROVE_APP) {
							if (destination.callbacks()._proof_requested) {
								try {
									if (destination.callbacks()._proof_requested(packet)) {
										packet.prove();
									}
								}
								catch (std::exception& e) {
									ERROR(std::string("Error while executing proof request callback. The contained exception was: ") + e.what());
								}
							}
						}
					}
					else {
						DEBUG("Transport::inbound: Packet destination type " + std::to_string(packet.destination_type()) + " mismatch, ignoring");
					}
				}
				else {
					DEBUG("Transport::inbound: Local destination " + packet.destination_hash().toHex() + " not found, not handling packet locally");
				}
			}
		}

		// Handling for proofs and link-request proofs
		else if (packet.packet_type() == Type::Packet::PROOF) {
			TRACE("Transport::inbound: Packet is PROOF");
			if (packet.context() == Type::Packet::LRPROOF) {
				TRACE("Transport::inbound: Packet is LINK PROOF");
				// This is a link request proof, check if it
				// needs to be transported
				if ((true) && _link_table.find(packet.destination_hash()) != _link_table.end()) {
					DEBUG("LRPROOF-XPORT: handling proof for link " + packet.destination_hash().toHex().substr(0,8));
					LinkEntry& link_entry = (*_link_table.find(packet.destination_hash())).second;
					WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - FWD: " + link_entry._receiving_interface.toString() + " (" + zone_tag(is_backbone_interface(link_entry._receiving_interface)) + ") LRPROOF");
					DEBUG("LRPROOF-XPORT: recv_iface=" + packet.receiving_interface().toString() + " entry_out=" + link_entry._outbound_interface.toString() + " entry_recv=" + link_entry._receiving_interface.toString());

					bool interface_match = (packet.receiving_interface() == link_entry._outbound_interface);
					// A proof whose hop count is not that of the link's way did not
					// come that way: on LoRa the node may hear it from beyond its
					// next hop, before the next hop passes it on. Sent on with its
					// count, it made the side that asked for the link expect
					// everything a hop sooner than the next hop delivers it, and
					// the link came up and carried nothing. It is left alone; the
					// next hop's copy is no duplicate of it (a link request proof
					// does not go into the duplicate filter) and brings the link
					// up (RETICULUM_BEHAVIOUR.md §3). Reticulum 1.6 re-balances
					// the link to the new count instead, which holds only where
					// what is heard once one way is heard both ways every time.
					const bool hops_match = (packet.hops() == link_entry._remaining_hops);
					if (interface_match && !hops_match) {
						WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LRPROOF-DROP: " + std::to_string(packet.hops()) + " hops, the link's way has " + std::to_string(link_entry._remaining_hops));
					}
					else if (interface_match) {
						try {
							size_t expected_size = (Type::Identity::SIGLENGTH/8 + Type::Link::ECPUBSIZE/2);
							size_t expected_size_with_mtu = expected_size + Type::Link::LINK_MTU_SIZE;
							if (packet.data().size() == expected_size || packet.data().size() == expected_size_with_mtu) {
								Bytes signalling_bytes;
								if (packet.data().size() == expected_size_with_mtu) {
									signalling_bytes = Link::signalling_bytes(Link::mtu_from_lp_packet(packet), Link::mode_from_lp_packet(packet));
								}

								Bytes peer_pub_bytes = packet.data().mid(Type::Identity::SIGLENGTH/8, Type::Link::ECPUBSIZE/2);
								Identity peer_identity = Identity::recall(link_entry._destination_hash);
								if (!peer_identity) {
									WLOG(packet, "TO: " + short_hash(link_entry._destination_hash) + " (" + dest_zone(link_entry._destination_hash) + ") - LRPROOF-FAIL: no identity in cache");
								}
								else {
								DEBUG("LRPROOF-XPORT: peer identity recalled for " + link_entry._destination_hash.toHex().substr(0,8));
								Bytes peer_sig_pub_bytes = peer_identity.get_public_key().mid(Type::Link::ECPUBSIZE/2, Type::Link::ECPUBSIZE/2);

								Bytes signed_data = packet.destination_hash() + peer_pub_bytes + peer_sig_pub_bytes + signalling_bytes;
								Bytes signature = packet.data().left(Type::Identity::SIGLENGTH/8);

								if (peer_identity.validate(signature, signed_data)) {
									DEBUG("LRPROOF-XPORT: VALIDATED, forwarding to " + link_entry._receiving_interface.toString());
									// CBA RESERVE
									//Bytes new_raw = packet.raw().left(1);
									Bytes new_raw(512);
									new_raw << packet.raw().left(1);
									new_raw << packet.hops();
									new_raw << packet.raw().mid(2);
									DEBUG("LRPROOF-XPORT: new_raw size=" + std::to_string(new_raw.size()) + " hops=" + std::to_string(packet.hops()) + " flags=0x" + new_raw.left(1).toHex() + " dest=" + new_raw.mid(2, 10).toHex().substr(0,16));
									link_entry._validated = true;
									transmit(link_entry._receiving_interface, new_raw, far_ends(link_entry._hops, link_entry._remaining_hops));
									++_activity.packets_relayed;
									DEBUG("LRPROOF-XPORT: transmit() returned OK");
								}
								else {
									WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LRPROOF-FAIL: invalid signature");
								}
								} // end peer_identity valid
							}
							else {
								WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LRPROOF-FAIL: bad size " + std::to_string(packet.data().size()) + " expected " + std::to_string(expected_size));
							}
						}
						catch (std::exception& e) {
							WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LRPROOF-FAIL: " + std::string(e.what()));
						}
					}
					else {
						WLOG(packet, "TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LRPROOF-FAIL: iface mismatch");
					}
				}
				else {
					// Not in link_table or transport not enabled — check
					// if we can deliver it to a local pending link
					NOTICE("[PROOF] - TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - LRPROOF-DROP not in link_table (lt=" + std::to_string(_link_table.size()) + " pl=" + std::to_string(_pending_links.size()) + ")");
					// CBA Must make a copy of _pending_links before traversing since it gets modified
					//for (auto link : _pending_links) {
					std::set<Link> pending_links(_pending_links);
					for (auto& link : pending_links) {
						TRACEF("Checking for link request handling by pending link %s", link.link_id().toHex().c_str());
						if (link.link_id() == packet.destination_hash()) {
							TRACE("Requesting pending link to validate proof");
							const_cast<Link&>(link).validate_proof(packet);
						}
					}
				}
			}
			else if (packet.context() == Type::Packet::RESOURCE_PRF) {
				TRACE("Transport::inbound: Packet is RESOURCE PROOF");
				std::set<Link> active_links(_active_links);
				for (auto& link : active_links) {
					if (link.link_id() == packet.destination_hash()) {
						const_cast<Link&>(link).receive(packet);
					}
				}
			}
			else {
				TRACE("Transport::inbound: Packet is regular PROOF");
				if (packet.destination_type() == Type::Destination::LINK) {
					std::set<Link> active_links(_active_links);
					for (auto& link : active_links) {
						if (link.link_id() == packet.destination_hash()) {
							packet.link(link);
						}
					}
				}

				Bytes proof_hash;
				if (packet.data().size() == Type::PacketReceipt::EXPL_LENGTH) {
					proof_hash = packet.data().left(Type::Identity::HASHLENGTH/8);
				}

				// Check if this proof needs to be transported
				if ((true) && flatmap_find(_reverse_table, packet.destination_hash()) != _reverse_table.end()) {
					ReverseEntry reverse_entry = (*flatmap_find(_reverse_table, packet.destination_hash())).second;
					// A packet is proven once: the entry goes now, whether or not
					// the proof came in on the right interface (Python pops it).
					// It used to stay for its full 30 minutes.
					flatmap_erase(_reverse_table, packet.destination_hash());
					NOTICE("[PROOF] - FROM: " + packet.receiving_interface().toString() + " (" + zone_tag(is_backbone_interface(packet.receiving_interface())) + ") - TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - FWD: " + reverse_entry._receiving_interface.toString() + " (" + zone_tag(is_backbone_interface(reverse_entry._receiving_interface)) + ") REV");
					if (packet.receiving_interface() == reverse_entry._outbound_interface) {
						TRACE("Proof received on correct interface, transporting it via " + reverse_entry._receiving_interface.toString());
						// CBA RESERVE
						//Bytes new_raw = packet.raw().left(1);
						Bytes new_raw(512);
						new_raw << packet.raw().left(1);
						new_raw << packet.hops();
						new_raw << packet.raw().mid(2);
						transmit(reverse_entry._receiving_interface, new_raw, far_ends(packet.hops(), reverse_entry._origin_hops));
						++_activity.packets_relayed;
					}
					else {
						DEBUG("Proof received on wrong interface, not transporting it.");
					}
				}
				else {
					NOTICE("[PROOF] - TO: " + short_hash(packet.destination_hash()) + " (" + dest_zone(packet.destination_hash()) + ") - NO-REV cannot forward");
				}

				std::list<PacketReceipt> cull_receipts;
				for (auto& receipt : _receipts) {
					bool receipt_validated = false;
					if (proof_hash) {
						// Only test validation if hash matches
						if (receipt.hash() == proof_hash) {
							receipt_validated = receipt.validate_proof_packet(packet);
						}
					}
					else if (packet.destination_type() != Type::Destination::LINK
					         && receipt.truncated_hash() != packet.destination_hash()) {
						// An implicit proof names no packet, but it is
						// addressed to the start of the hash of the one it
						// proves (a link's packet's, to the link). Only the
						// receipt of that packet can match: the others are
						// spared a signature check each, for every proof
						// that passes through while a receipt is open.
					}
					else {
						// TODO: This looks like it should actually
						// be rewritten when implicit proofs are added.

						// In case of an implicit proof, we have
						// to check every single outstanding receipt
						receipt_validated = receipt.validate_proof_packet(packet);
					}

					// CBA TODO requires modifying of collection while iterating which is forbidden
					if (receipt_validated) {
						cull_receipts.push_back(receipt);
					}
				}
				// CBA since modifying of collection while iterating is forbidden
				for (auto& receipt : cull_receipts) {
					_receipts.remove(receipt);
				}
			}
		}
	}

	// Heap telemetry: snapshot at exit (MUTED)
	// {
	// 	size_t _heap_at_exit = OS::heap_available();
	// 	int _inbound_delta = (int)_heap_at_exit - (int)_heap_at_entry;
	// 	static uint32_t _tel_pkt_count = 0;
	// 	++_tel_pkt_count;
	// 	if (_inbound_delta < -64 || (_tel_pkt_count % 100 == 0)) {
	// 		VERBOSEF("[HEAP-TEL] inbound: %d bytes (heap=%u pin=%u bma=%u phl=%u lt=%u revr=%u)",
	// 			_inbound_delta, (uint32_t)_heap_at_exit, _packets_received,
	// 			_firewall_mentioned_addresses.size(), _packet_hashlist.size(),
	// 			_link_table.size(), _reverse_table.size());
	// 	}
	// }
}

// ── Tunnel synthesis (RETICULUM_BEHAVIOUR.md §14) ─────────────────────────

// The extension's keys: those of an interface discovery announce (§5).
static const uint8_t TUNNEL_EXT_TRANSPORT = 0x01;
static const uint8_t TUNNEL_EXT_PR_COST   = 0xFA;
static const uint8_t TUNNEL_EXT_DST_COST  = 0xFB;
static const uint8_t TUNNEL_EXT_VERSION   = 0xFC;
static const uint8_t TUNNEL_EXT_IMPL      = 0xFD;
static const size_t TUNNEL_KEY_BYTES  = Type::Identity::KEYSIZE/8;            // 64
static const size_t TUNNEL_IF_BYTES   = Type::Identity::HASHLENGTH/8;         // 32
static const size_t TUNNEL_RAND_BYTES = Type::Identity::TRUNCATED_HASHLENGTH/8; // 16
static const size_t TUNNEL_SIG_BYTES  = Type::Identity::SIGLENGTH/8;          // 64
static const size_t TUNNEL_FIXED_BYTES = TUNNEL_KEY_BYTES + TUNNEL_IF_BYTES + TUNNEL_RAND_BYTES + TUNNEL_SIG_BYTES;

/*static*/ Bytes Transport::tunnel_synthesis_data(const Interface& interface) {
	Utilities::Pack::Writer ext;
	ext.map(5);
	ext.whole(TUNNEL_EXT_IMPL);      ext.str(_implementation_name);
	ext.whole(TUNNEL_EXT_VERSION);   ext.str(_implementation_version);
	ext.whole(TUNNEL_EXT_TRANSPORT); ext.flag(Reticulum::transport_enabled());
	ext.whole(TUNNEL_EXT_DST_COST);  ext.float64(_announce_cost / 256.0);
	ext.whole(TUNNEL_EXT_PR_COST);   ext.float64(_path_request_cost / 256.0);

	Bytes named;  // public key, interface hash, random bytes
	named << _identity.get_public_key() << interface.get_hash() << Identity::get_random_hash();
	Bytes signed_part = named + ext.bytes();
	Bytes data = named + _identity.sign(signed_part) + ext.bytes();
	return data;
}

/*static*/ void Transport::synthesize_tunnel(const Interface& interface) {
	if (!_identity || !interface) return;
	Destination synthesize({Type::NONE}, Type::Destination::OUT, Type::Destination::PLAIN, APP_NAME, "tunnel.synthesize");
	Packet packet(synthesize, interface, tunnel_synthesis_data(interface), Type::Packet::DATA, Type::Packet::CONTEXT_NONE,
	              Type::Transport::BROADCAST, Type::Packet::HEADER_1);
	packet.send();
	DEBUG("[TUNNEL] synthesis sent on " + interface.toString());
}

// Whether a name or version is something a node would show as it is:
// printable ASCII, not empty, not long.
static bool tunnel_text_ok(const std::string& text) {
	if (text.empty() || text.size() > 64) return false;
	for (char c : text) if (c < 0x20 || c > 0x7e) return false;
	return true;
}

/*static*/ void Transport::tunnel_synthesize_handler(const Bytes& data, const Packet& packet) {
	if (!packet.receiving_interface()) return;
	auto tunnel_reject = [](const char* why, const Packet& packet) {
		uint32_t n = ++_tunnel_synthesis_rejected;
		if (n % 16 == 1) {
			NOTICE(std::string("[TUNNEL] synthesis on ") + packet.receiving_interface().toString() + " rejected: " + why
			       + " (" + std::to_string(n) + " so far)");
		}
	};
	if (data.size() < TUNNEL_FIXED_BYTES) { tunnel_reject("too short", packet); return; }
	if (data.size() > Type::Reticulum::MDU) { tunnel_reject("too long", packet); return; }

	const Bytes public_key = data.left(TUNNEL_KEY_BYTES);
	const size_t signature_at = TUNNEL_KEY_BYTES + TUNNEL_IF_BYTES + TUNNEL_RAND_BYTES;
	const Bytes signature = data.mid(signature_at, TUNNEL_SIG_BYTES);
	const Bytes extension = data.size() > TUNNEL_FIXED_BYTES ? data.mid(TUNNEL_FIXED_BYTES) : Bytes();
	const Bytes signed_part = data.left(signature_at) + extension;

	Identity remote(false);
	remote.load_public_key(public_key);
	if (!remote.pub() || !remote.validate(signature, signed_part)) { tunnel_reject("bad signature", packet); return; }

	std::string implementation, version;
	bool is_transport = false;
	double dst_cost = 0, pr_cost = 0;
	if (extension) {
		Utilities::Pack::Reader reader(extension);
		size_t entries = 0;
		if (!reader.map(entries)) { tunnel_reject("extension not a map", packet); return; }
		uint8_t seen = 0;  // one bit per required key
		for (size_t i = 0; i < entries; i++) {
			if (reader.peek() != Utilities::Pack::Reader::KIND_INTEGER) { tunnel_reject("extension key not a number", packet); return; }
			double key_number = 0;
			reader.number(key_number);
			const int key = (int)key_number;
			bool ok = true;
			if (key == TUNNEL_EXT_IMPL) { ok = reader.str(implementation) && tunnel_text_ok(implementation); seen |= 1; }
			else if (key == TUNNEL_EXT_VERSION) { ok = reader.str(version) && tunnel_text_ok(version) && version[0] >= '0' && version[0] <= '9'; seen |= 2; }
			else if (key == TUNNEL_EXT_TRANSPORT) { ok = reader.flag(is_transport); seen |= 4; }
			else if (key == TUNNEL_EXT_DST_COST) { ok = reader.peek() == Utilities::Pack::Reader::KIND_FLOAT && reader.number(dst_cost); seen |= 8; }
			else if (key == TUNNEL_EXT_PR_COST) { ok = reader.peek() == Utilities::Pack::Reader::KIND_FLOAT && reader.number(pr_cost); seen |= 16; }
			else { ok = reader.skip(); }
			if (!ok) { tunnel_reject("extension entry of the wrong kind", packet); return; }
		}
		if (seen != 31) { tunnel_reject("extension misses an entry", packet); return; }
	}

	const_cast<Interface&>(packet.receiving_interface()).remote(remote.hash(), implementation, version);
	char costs[48];
	snprintf(costs, sizeof(costs), "costs %.2f/%.2f", dst_cost, pr_cost);
	NOTICE("[TUNNEL] " + packet.receiving_interface().toString() + " is " + remote.hash().toHex()
	       + (extension ? " (" + implementation + " " + version + ", transport " + (is_transport ? "on, " : "off, ") + costs + ")"
	                    : std::string(" (no implementation info)")));
}

/*static*/ void Transport::handle_tunnel(const Bytes& tunnel_id, const Interface& interface) {
// TODO

}

/*static*/ void Transport::register_interface(Interface& interface) {
	TRACE("Transport: Registering interface " + interface.get_hash().toHex() + " " + interface.toString());
#if defined(INTERFACES_SET)
	_interfaces.insert(interface);
#elif defined(INTERFACES_LIST)
	_interfaces.push_back(interface);
#elif defined(INTERFACES_MAP)
	_interfaces.insert({interface.get_hash(), interface});
#endif
	// CBA TODO set or add transport as listener on interface to receive incoming packets?
}

/*static*/ void Transport::register_local_client_interface(Interface& interface) {
	interface.is_local_client(true);
	interface.is_backbone(false);
	TRACE("Transport: Registered trusted local client interface " + interface.toString());
}

// RETICULUM_BEHAVIOUR.md §2: who is waiting on a path request we forwarded.
// A later asker joins the destination's entry; a new entry lasts as long as a
// path request does, and only so many destinations are remembered at once.
/*static*/ void Transport::remember_asker(const Bytes& destination_hash, const Interface& asker) {
	static const size_t MAX_REMEMBERED_DESTINATIONS = 64;
	if (!asker) { return; }
	auto entry = flatmap_find(_discovery_path_requests, destination_hash);
	if (entry != _discovery_path_requests.end()) {
		std::vector<Interface>& askers = entry->second._requesting_interfaces;
		if (std::find(askers.begin(), askers.end(), asker) == askers.end()) {
			askers.push_back(asker);
		}
		return;
	}
	if (_discovery_path_requests.size() >= MAX_REMEMBERED_DESTINATIONS) { return; }
	double expires = OS::time() + Type::Transport::PATH_REQUEST_TIMEOUT;
	_discovery_path_requests.push_back({destination_hash, PathRequestEntry(destination_hash, expires, asker)});
}

// RETICULUM_BEHAVIOUR.md §2: an accepted announce goes at once, as a path
// response, to everyone waiting on a path request we forwarded for it.
/*static*/ void Transport::answer_forwarded_path_requests(const Packet& announce) {
	const Bytes& destination_hash = announce.destination_hash();
	auto entry = flatmap_find(_discovery_path_requests, destination_hash);
	if (entry == _discovery_path_requests.end()) { return; }
	const std::vector<Interface> askers = std::move(entry->second._requesting_interfaces);
	_discovery_path_requests.erase(entry);

	Destination announced(Identity::recall(destination_hash), Type::Destination::OUT, Type::Destination::SINGLE, destination_hash);
	for (const Interface& asker : askers) {
		NOTICE("PATH-ANSWER - " + destination_hash.toHex().substr(0,8) + " to " + asker.toString() + " (waiting request)");
		Packet response(announced, asker, announce.data(), Type::Packet::ANNOUNCE, Type::Packet::PATH_RESPONSE,
		                Type::Transport::TRANSPORT, Type::Packet::HEADER_2, _identity.hash(), true, announce.context_flag());
		response.hops(announce.hops());
		response.send();
	}
}

/*static*/ size_t Transport::forget_interface_routes(const Interface& interface) {
	size_t forgotten = 0;
	const Bytes interface_hash = interface.get_hash();
	for (auto iter = _destination_table.begin(); iter != _destination_table.end(); ) {
		auto& paths = iter->second;
		size_t before = paths.size();
		paths.erase(std::remove_if(paths.begin(), paths.end(),
		                           [&](const PathEntry& path) { return path.receiving_interface == interface_hash; }),
		            paths.end());
		forgotten += before - paths.size();
		if (paths.empty()) {
			iter = _destination_table.erase(iter);
		}
		else {
			++iter;
		}
	}
	for (auto iter = _link_table.begin(); iter != _link_table.end(); ) {
		if (iter->second._receiving_interface == interface || iter->second._outbound_interface == interface) {
			iter = _link_table.erase(iter);
			forgotten++;
		}
		else {
			++iter;
		}
	}
	size_t reverse_before = _reverse_table.size();
	_reverse_table.erase(std::remove_if(_reverse_table.begin(), _reverse_table.end(),
	                                    [&](const std::pair<Bytes, ReverseEntry>& entry) {
		                                    return entry.second._receiving_interface == interface ||
		                                           entry.second._outbound_interface == interface;
	                                    }),
	                     _reverse_table.end());
	forgotten += reverse_before - _reverse_table.size();
	return forgotten;
}

/*static*/ void Transport::deregister_interface(const Interface& interface) {
	TRACE("Transport: Deregistering interface " + interface.toString());
#if defined(INTERFACES_SET)
	//for (auto iter = _interfaces.begin(); iter != _interfaces.end(); ++iter) {
	//	if ((*iter).get() == interface) {
	//		_interfaces.erase(iter);
	//		TRACE("Transport::deregister_interface: Found and removed interface " + (*iter).get().toString());
	//		break;
	//	}
	//}
	//auto iter = _interfaces.find(interface);
	auto iter = _interfaces.find(const_cast<Interface&>(interface));
	if (iter != _interfaces.end()) {
		_interfaces.erase(iter);
		TRACE("Transport::deregister_interface: Found and removed interface " + (*iter).get().toString());
	}
#elif defined(INTERFACES_LIST)
	for (auto iter = _interfaces.begin(); iter != _interfaces.end(); ++iter) {
		if ((*iter).get() == interface) {
			_interfaces.erase(iter);
			TRACE("Transport::deregister_interface: Found and removed interface " + (*iter).get().toString());
			break;
		}
	}
#elif defined(INTERFACES_MAP)
	auto iter = _interfaces.find(interface.get_hash());
	if (iter != _interfaces.end()) {
		TRACE("Transport::deregister_interface: Found and removed interface " + (*iter).second.toString());
		_interfaces.erase(iter);
	}
#endif
}

/*static*/ void Transport::register_destination(Destination& destination) {
	//TRACE("!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!");
	TRACE("Transport: Registering destination " + destination.toString());
	destination.mtu(Type::Reticulum::MTU);
	if (destination.direction() == Type::Destination::IN) {
#if defined(DESTINATIONS_SET)
		for (auto& registered_destination : _destinations) {
			if (destination.hash() == registered_destination.hash()) {
				throw std::runtime_error("Attempt to register an already registered destination.");
			}
		}

		// CBA ACCUMULATES
		_destinations.insert(destination);
#elif defined(DESTINATIONS_MAP)
		auto iter = _destinations.find(destination.hash());
		if (iter != _destinations.end()) {
			throw std::runtime_error("Attempt to register an already registered destination.");
		}

		// CBA ACCUMULATES
		_destinations.insert({destination.hash(), destination});
#endif

		if (_owner && _owner.is_connected_to_shared_instance()) {
			if (destination.type() == Type::Destination::SINGLE) {
				TRACE("Transport:register_destination: Announcing destination " + destination.toString());
				destination.announce({}, true);
			}
		}
	}
	else {
		TRACE("Transport:register_destination: Skipping registration (not direction IN) of destination " + destination.toString());
	}

/*
#if defined(DESTINATIONS_SET)
	for (const Destination& destination : _destinations) {
#elif defined(DESTINATIONS_MAP)
	for (auto& [hash, destination] : _destinations) {
#endif
		TRACE("Transport::register_destination: Listed destination " + destination.toString());
	}
*/
	//TRACE("!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!");
}

/*static*/ void Transport::deregister_destination(const Destination& destination) {
	TRACE("Transport: Deregistering destination " + destination.toString());
#if defined(DESTINATIONS_SET)
	if (_destinations.find(destination) != _destinations.end()) {
		_destinations.erase(destination);
		TRACE("Transport::deregister_destination: Found and removed destination " + destination.toString());
	}
#elif defined(DESTINATIONS_MAP)
	auto iter = _destinations.find(destination.hash());
	if (iter != _destinations.end()) {
		TRACE("Transport::deregister_destination: Found and removed destination " + (*iter).second.toString());
		_destinations.erase(iter);
	}
#endif
}

/*static*/ void Transport::register_link(Link& link) {
	TRACE("Transport: Registering link " + link.toString());
	if (link.initiator()) {
		// CBA ACCUMULATES
		_pending_links.insert(link);
	}
	else {
		// CBA ACCUMULATES
		_active_links.insert(link);
	}
}

/*static*/ void Transport::activate_link(Link& link) {
	TRACE("Transport: Activating link " + link.toString());
	if (_pending_links.find(link) != _pending_links.end()) {
		if (link.status() != Type::Link::ACTIVE) {
			throw std::runtime_error("Invalid link state for link activation: " + std::to_string(link.status()));
		}
		_pending_links.erase(link);
		// CBA ACCUMULATES
		_active_links.insert(link);
		link.status(Type::Link::ACTIVE);
	}
	else {
		ERROR("Attempted to activate a link that was not in the pending table");
	}
}

/*
Registers an announce handler.

:param handler: Must be an object with an *aspect_filter* attribute and a *received_announce(destination_hash, announced_identity, app_data)* callable. See the :ref:`Announce Example<example-announce>` for more info.
*/
/*static*/ void Transport::register_announce_handler(HAnnounceHandler handler) {
	TRACE("Transport: Registering announce handler " + handler->aspect_filter());
	_announce_handlers.insert(handler);
}

/*
Deregisters an announce handler.

:param handler: The announce handler to be deregistered.
*/
/*static*/ void Transport::deregister_announce_handler(HAnnounceHandler handler) {
	TRACE("Transport: Deregistering announce handler " + handler->aspect_filter());
	if (_announce_handlers.find(handler) != _announce_handlers.end()) {
		_announce_handlers.erase(handler);
		TRACE("Transport::deregister_announce_handler: Found and removed handler" + handler->aspect_filter());
	}
}

/*static*/ Interface Transport::find_interface_from_hash(const Bytes& interface_hash) {
#if defined(INTERFACES_SET)
	for (const Interface& interface : _interfaces) {
		if (interface.get_hash() == interface_hash) {
			TRACE("Transport::find_interface_from_hash: Found interface " + interface.toString());
			return interface;
		}
	}
#elif defined(INTERFACES_LIST)
	for (Interface& interface : _interfaces) {
		if (interface.get_hash() == interface_hash) {
			TRACE("Transport::find_interface_from_hash: Found interface " + interface.toString());
			return interface;
		}
	}
#elif defined(INTERFACES_MAP)
	auto iter = _interfaces.find(interface_hash);
	if (iter != _interfaces.end()) {
		TRACE("Transport::find_interface_from_hash: Found interface " + (*iter).second.toString());
		return (*iter).second;
	}
#endif

	return {Type::NONE};
}

/*static*/ bool Transport::should_cache_packet(const Packet& packet) {
	// TODO: Rework the caching system. It's currently
	// not very useful to even cache Resource proofs,
	// disabling it for now, until redesigned.
	// if packet.context == RNS.Packet.RESOURCE_PRF:
	//     return True

	return false;
}

// When caching packets to storage, they are written
// exactly as they arrived over their interface. This
// means that they have not had their hop count
// increased yet! Take note of this when reading from
// the packet cache.
/*static*/ bool Transport::cache_packet(const Packet& packet, bool force_cache /*= false*/) {
	TRACE("Checking to see if packet " + packet.get_hash().toHex() + " should be cached");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	if (should_cache_packet(packet) || force_cache) {
		// Held in RAM rather than written to flash per announce: every flash
		// write stalls both cores, and an announce flood meant one write per
		// announce plus a bulk delete every minute (13-17 s stalls on the
		// bench). write_path_table() writes the few behind persisted paths.
		const Bytes& packet_hash = packet.get_hash();
		for (const auto& cached : _announce_cache) {
			if (cached.packet_hash == packet_hash) { return true; }
		}
		// Prune before adding: the caller inserts this announce's path entry
		// only after caching it, so it is not referenced yet.
		if (_announce_cache.size() >= (size_t)_path_table_maxsize * MAX_PATHS_PER_DEST + 16) {
			prune_announce_cache();
		}
		CachedAnnounce cached;
		cached.packet_hash = packet_hash;
		cached.raw = packet.raw();
		cached.sent_at = packet.sent_at();
		_announce_cache.push_back(cached);
		return true;
	}
#endif
	return false;
}

// The routes' announce hashes are gathered once and sorted. Asking the whole
// path table about each cached announce made this quadratic in the table's
// size, and it runs every minute.
/*static*/ void Transport::prune_announce_cache() {
	std::vector<Bytes> referenced;
	for (const auto& [destination_hash, deque] : _destination_table) {
		for (const auto& entry : deque) { referenced.push_back(entry.packet_hash); }
	}
	std::sort(referenced.begin(), referenced.end());
	_announce_cache.erase(std::remove_if(_announce_cache.begin(), _announce_cache.end(),
		[&referenced](const CachedAnnounce& cached) {
			return !std::binary_search(referenced.begin(), referenced.end(), cached.packet_hash);
		}),
		_announce_cache.end());
}

// Writes a RAM-cached announce to flash once, for a path being persisted.
// One not in RAM was restored from flash at boot, so it is already there.
/*static*/ void Transport::persist_cached_announce(const Bytes& packet_hash) {
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	for (auto& cached : _announce_cache) {
		if (cached.packet_hash != packet_hash) { continue; }
		if (cached.on_flash) { return; }
		try {
			Packet packet(Destination(Type::NONE), cached.raw);
			packet.sent_at(cached.sent_at);
			packet.unpack();
			char packet_cache_path[Type::Reticulum::FILEPATH_MAXSIZE];
			OS::join_path(packet_cache_path, sizeof(packet_cache_path), Reticulum::_cachepath, packet_hash.toHex().c_str());
			cached.on_flash = (Persistence::serialize(packet, packet_cache_path) > 0);
		}
		catch (std::exception& e) {
			ERROR("Exception occurred while persisting cached packet.");
			ERRORF("The contained exception was: %s", e.what());
		}
		return;
	}
#endif
}

/*static*/ Packet Transport::get_cached_packet(const Bytes& packet_hash) {
	TRACE("Loading packet " + packet_hash.toHex() + " from cache storage");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	for (const auto& cached : _announce_cache) {
		if (cached.packet_hash == packet_hash) {
			Packet packet(Destination(Type::NONE), cached.raw);
			packet.sent_at(cached.sent_at);
			packet.cached(true);
			packet.unpack();
			return packet;
		}
	}
	try {

		char packet_cache_path[Type::Reticulum::FILEPATH_MAXSIZE];
		OS::join_path(packet_cache_path, sizeof(packet_cache_path), Reticulum::_cachepath, packet_hash.toHex().c_str());
		Packet packet({Type::NONE});
		if (Persistence::deserialize(packet, packet_cache_path) > 0) {
			packet.unpack();
		}
		return packet;
	}
	catch (std::exception& e) {
		ERROR("Exception occurred while getting cached packet.");
		ERRORF("The contained exception was: %s", e.what());
	}
#endif
	return {Type::NONE};
}

/*static*/ bool Transport::clear_cached_packet(const Bytes& packet_hash) {
	TRACE("Clearing packet " + packet_hash.toHex() + " from cache storage");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	_announce_cache.erase(std::remove_if(_announce_cache.begin(), _announce_cache.end(),
		[&packet_hash](const CachedAnnounce& cached) { return cached.packet_hash == packet_hash; }),
		_announce_cache.end());
	try {
		char packet_cache_path[Type::Reticulum::FILEPATH_MAXSIZE];
		OS::join_path(packet_cache_path, sizeof(packet_cache_path), Reticulum::_cachepath, packet_hash.toHex().c_str());
		double start_time = OS::time();
		bool success = RNS::Utilities::OS::remove_file(packet_cache_path);
		double diff_time = OS::time() - start_time;
		if (diff_time < 1.0) {
			DEBUG("Remove cached packet in " + std::to_string((int)(diff_time*1000)) + " ms");
		}
		else {
			DEBUG("Remove cached packet in " + std::to_string(diff_time) + " s");
		}
	}
	catch (std::exception& e) {
		ERROR("Exception occurred while clearing cached packet.");
		ERRORF("The contained exception was: %s", e.what());
	}
#endif
	return false;
}

/*static*/ bool Transport::cache_request_packet(const Packet& packet) {
	if (packet.data().size() == Type::Identity::HASHLENGTH/8) {
		const Packet& cached_packet = get_cached_packet(packet.data());

		// The cache holds announces as they arrived but not the interface
		// they arrived on. Replayed without one, the firewall cannot tell
		// which side a packet came from (it asserted, and any cache request
		// for a cached announce rebooted the node). So only a packet that
		// knows its interface is replayed; otherwise the request goes on as
		// an ordinary packet, as when nothing is cached.
		if (cached_packet && cached_packet.receiving_interface()) {
			// If the packet was retrieved from the local
			// cache, replay it to the Transport instance,
			// so that it can be directed towards it original
			// destination.
			inbound(cached_packet.raw(), cached_packet.receiving_interface());
			return true;
		}
		else {
			return false;
		}
	}
	else {
		return false;
	}
}

/*static*/ void Transport::cache_request(const Bytes& packet_hash, const Destination& destination) {
	const Packet& cached_packet = get_cached_packet(packet_hash);
	if (cached_packet && cached_packet.receiving_interface()) {
		// The packet was found in the local cache,
		// replay it to the Transport instance
		// (only with its interface: see cache_request_packet()).
		inbound(cached_packet.raw(), cached_packet.receiving_interface());
	}
	else {
		// The packet is not in the local cache,
		// query the network.
		Packet request(destination, packet_hash, Type::Packet::DATA, Type::Packet::CACHE_REQUEST);
		request.send();
	}
}

// Whether route a is chosen over route b (RETICULUM_BEHAVIOUR.md §16): the
// route of the newer announce, by the time its destination emitted it, as
// Reticulum keeps the path of the newest announce it took; between
// announces emitted in the same second, the better score, the link's speed
// over the hops. The score alone used to decide, so an older announce's
// route over fewer hops was chosen over the newer's: after a neighbour moved
// away, the node kept sending through it until that route expired, a day
// after its announce.
static bool route_before(const Transport::PathEntry& a, double score_a, const Transport::PathEntry& b, double score_b) {
	if (a.emitted != b.emitted) return a.emitted > b.emitted;
	return score_a > score_b;
}

/*static*/ const Transport::PathEntry* Transport::select_path(const Bytes& destination_hash) {
	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end()) return nullptr;

	const auto& deque = iter->second;
	double now = OS::time();
	const PathEntry* best = nullptr;
	double best_score = -1.0;

	for (const auto& entry : deque) {
		if (entry.is_expired(now)) continue;
		Interface iface = find_interface_from_hash(entry.receiving_interface);
		uint32_t bitrate = iface ? iface.bitrate() : 0;
		double s = entry.score(bitrate);
		if (!best || route_before(entry, s, *best, best_score)) {
			best_score = s;
			best = &entry;
		}
	}
	return best;
}

// What came in on the backbone is not sent back out on it. The backbone's
// server made this node the next hop, or asked it for a path, for the sake
// of the node's radio side, so a path heard there is the one meant, however
// slow it is next to the backbone. select_path() alone picked the backbone
// path whenever there was one: the packet was dropped as leading back where
// it came from, and the request went unanswered, the requester being the
// next hop.
/*static*/ const Transport::PathEntry* Transport::select_path_for(const Bytes& destination_hash, const Interface& arrived_on) {
	const PathEntry* best = select_path(destination_hash);
	if (!best || !arrived_on || !arrived_on.is_backbone()) return best;
	Interface chosen = find_interface_from_hash(best->receiving_interface);
	if (!chosen || !chosen.is_backbone()) return best;

	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end()) return best;
	double now = OS::time();
	const PathEntry* off_backbone = nullptr;
	double off_backbone_score = -1.0;
	for (const auto& entry : iter->second) {
		if (entry.is_expired(now)) continue;
		Interface iface = find_interface_from_hash(entry.receiving_interface);
		if (!iface || iface.is_backbone()) continue;
		double s = entry.score(iface.bitrate());
		if (!off_backbone || route_before(entry, s, *off_backbone, off_backbone_score)) {
			off_backbone_score = s;
			off_backbone = &entry;
		}
	}
	return off_backbone ? off_backbone : best;
}

/*static*/ std::vector<Transport::PathEntry> Transport::select_all_paths(const Bytes& destination_hash) {
	std::vector<PathEntry> result;
	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end()) return result;

	double now = OS::time();
	for (const auto& entry : iter->second) {
		if (entry.is_expired(now)) continue;
		result.push_back(entry);
	}
	// In the order select_path() ranks them: the newest announce's first
	std::stable_sort(result.begin(), result.end(),
		[&](const PathEntry& a, const PathEntry& b) {
			Interface iface_a = find_interface_from_hash(a.receiving_interface);
			Interface iface_b = find_interface_from_hash(b.receiving_interface);
			uint32_t br_a = iface_a ? iface_a.bitrate() : 0;
			uint32_t br_b = iface_b ? iface_b.bitrate() : 0;
			return route_before(a, a.score(br_a), b, b.score(br_b));
		});
	return result;
}

/*static*/ bool Transport::remove_path(const Bytes& destination_hash) {
	if (_destination_table.erase(destination_hash) > 0) {
		// CBA also remove cached announce packet if exists
	}
	return false;
}

/*
:param destination_hash: A destination hash as *bytes*.
:returns: *True* if a path to the destination is known, otherwise *False*.
*/
/*static*/ bool Transport::has_path(const Bytes& destination_hash) {
	return select_path(destination_hash) != nullptr;
}

/*
:param destination_hash: A destination hash as *bytes*.
:returns: The number of hops to the specified destination, or ``RNS.Transport.PATHFINDER_M`` if the number of hops is unknown.
*/
/*static*/ uint8_t Transport::hops_to(const Bytes& destination_hash) {
	const PathEntry* entry = select_path(destination_hash);
	if (entry) {
		return entry->hops;
	}
	else {
		return PATHFINDER_M;
	}
}

/*
:param destination_hash: A destination hash as *bytes*.
:returns: The destination hash as *bytes* for the next hop to the specified destination, or *None* if the next hop is unknown.
*/
/*static*/ Bytes Transport::next_hop(const Bytes& destination_hash) {
	const PathEntry* entry = select_path(destination_hash);
	if (entry) {
		return entry->next_hop;
	}
	else {
		return {};
	}
}

/*
:param destination_hash: A destination hash as *bytes*.
:returns: The interface for the next hop to the specified destination, or *None* if the interface is unknown.
*/
/*static*/ Interface Transport::next_hop_interface(const Bytes& destination_hash) {
	const PathEntry* entry = select_path(destination_hash);
	if (entry) {
		return find_interface_from_hash(entry->receiving_interface);
	}
	else {
		return {Type::NONE};
	}
}

/*static*/ uint32_t Transport::next_hop_interface_bitrate(const Bytes& destination_hash) {
	const Interface& interface = next_hop_interface(destination_hash);
	if (interface) {
		return interface.bitrate();
	}
	else {
		return 0;
	}
}

/*static*/ uint16_t Transport::next_hop_interface_hw_mtu(const Bytes& destination_hash) {
	const Interface& interface = next_hop_interface(destination_hash);
	if (interface) {
		if (interface.AUTOCONFIGURE_MTU() || interface.FIXED_MTU()) return interface.HW_MTU();
		else return 0;
	}
	else {
		return 0;
	}
}

/*static*/ double Transport::next_hop_per_bit_latency(const Bytes& destination_hash) {
	uint32_t bitrate = next_hop_interface_bitrate(destination_hash);
	if (bitrate > 0) {
		return (1.0/(double)bitrate);
	}
	else {
		return 0.0;
	}
}

/*static*/ double Transport::next_hop_per_byte_latency(const Bytes& destination_hash) {
	double per_bit_latency = next_hop_per_bit_latency(destination_hash);
	if (per_bit_latency > 0.0) {
		return per_bit_latency*8.0;
	}
	else {
		return 0.0;
	}
}

/*static*/ double Transport::first_hop_timeout(const Bytes& destination_hash) {
	double latency = next_hop_per_byte_latency(destination_hash);
	if (latency > 0.0) {
		return RNS::Type::Reticulum::MTU * latency + RNS::Type::Reticulum::DEFAULT_PER_HOP_TIMEOUT;
	}
	else {
		return RNS::Type::Reticulum::DEFAULT_PER_HOP_TIMEOUT;
	}
}

/*static*/ double Transport::extra_link_proof_timeout(const Interface& interface) {
	if (interface) {
		return ((1.0/(double)interface.bitrate())*8.0)*RNS::Type::Reticulum::MTU;
	}
	else {
		return 0.0;
	}
}

/*static*/ bool Transport::expire_path(const Bytes& destination_hash) {
	// Remove ALL entries for this destination (hard delete, not soft-expire)
	return _destination_table.erase(destination_hash) > 0;
}

/*static*/ bool Transport::heard_from(const Bytes& destination_hash, const Interface& interface) {
	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end() || !interface) return false;

	const Bytes interface_hash = interface.get_hash();
	const double now = OS::time();
	bool found = false;
	for (auto& entry : iter->second) {
		if (!entry.is_expired(now) && entry.receiving_interface == interface_hash) {
			entry.timestamp = now;
			found = true;
		}
	}
	return found;
}

/*static*/ void Transport::doubt_path(const Bytes& destination_hash, double seconds) {
	const double now = OS::time();
	_doubted_paths.erase(std::remove_if(_doubted_paths.begin(), _doubted_paths.end(),
		[&](const std::pair<Bytes, DoubtedPath>& doubted) { return doubted.second.until <= now || doubted.first == destination_hash; }),
		_doubted_paths.end());
	// Full of doubts not yet over: the oldest goes.
	if (_doubted_paths.size() >= MAX_DOUBTED_PATHS) { _doubted_paths.erase(_doubted_paths.begin()); }
	DoubtedPath doubted;
	const PathEntry* route = select_path(destination_hash);
	if (route) {
		doubted.next_hop = route->next_hop;
		doubted.interface_hash = route->receiving_interface;
	}
	doubted.until = now + seconds;
	_doubted_paths.push_back({destination_hash, doubted});
}

/*static*/ bool Transport::path_doubted(const Bytes& destination_hash) {
	const double now = OS::time();
	for (const auto& doubted : _doubted_paths) {
		if (doubted.first == destination_hash) { return now < doubted.second.until; }
	}
	return false;
}

/*static*/ bool Transport::answers_doubt(const Bytes& destination_hash, const Bytes& next_hop, const Bytes& interface_hash) {
	const double now = OS::time();
	for (const auto& doubted : _doubted_paths) {
		if (doubted.first != destination_hash) { continue; }
		if (now >= doubted.second.until) { return false; }
		return next_hop != doubted.second.next_hop || interface_hash != doubted.second.interface_hash;
	}
	return false;
}

/*static*/ bool Transport::path_on_trial(const Bytes& destination_hash) {
	auto tried = flatmap_find(_tried_paths, destination_hash);
	if (tried == _tried_paths.end()) return false;
	const PathEntry* route = select_path(destination_hash);
	return route && route->packet_hash == tried->second.packet_hash && route->next_hop == tried->second.next_hop
		&& route->receiving_interface == tried->second.interface_hash;
}

/*static*/ bool Transport::end_trial(const Bytes& destination_hash, bool acknowledged) {
	auto tried = flatmap_find(_tried_paths, destination_hash);
	if (tried == _tried_paths.end()) return false;
	const TriedPath trial = tried->second;
	_tried_paths.erase(tried);
	if (acknowledged) return false;

	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end()) return false;
	auto& deque = iter->second;
	const size_t before = deque.size();
	deque.erase(std::remove_if(deque.begin(), deque.end(),
		[&trial](const PathEntry& e) {
			return e.packet_hash == trial.packet_hash && e.next_hop == trial.next_hop && e.receiving_interface == trial.interface_hash;
		}), deque.end());
	// The route on trial is gone already (a newer route ended the trial
	// before this): nothing comes back.
	if (deque.size() == before) return false;
	const double now = OS::time();
	for (const PathEntry& e : trial.replaced) {
		if (!e.is_expired(now) && deque.size() < MAX_PATHS_PER_DEST) { deque.push_back(e); }
	}
	if (deque.empty()) { _destination_table.erase(iter); }
	return true;
}

/*static*/ Bytes Transport::newest_path_announce(const Bytes& destination_hash) {
	const PathEntry* newest = select_path(destination_hash);
	return newest ? newest->packet_hash : Bytes();
}

// The route kept is the newest announce's, by emission. It was the route
// taken last: after a late copy of an older announce, that one's, and the
// newer announce's route went.
/*static*/ bool Transport::keep_newest_path(const Bytes& destination_hash) {
	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end()) return false;

	auto& deque = iter->second;
	const PathEntry* newest = select_path(destination_hash);
	if (!newest || deque.size() == 1) return false;

	const PathEntry kept = *newest;
	deque.clear();
	deque.push_back(kept);
	return true;
}

/*static*/ bool Transport::mark_path_unresponsive(const Bytes& destination_hash, const Bytes& blocked_interface /*= {}*/) {
	auto iter = _destination_table.find(destination_hash);
	if (iter == _destination_table.end()) return false;

	auto& deque = iter->second;
	if (!blocked_interface) {
		// No interface specified: remove all paths (backward compat)
		_destination_table.erase(iter);
		return true;
	}

	// Remove only entries matching the blocked interface
	size_t before = deque.size();
	deque.erase(std::remove_if(deque.begin(), deque.end(),
		[&blocked_interface](const PathEntry& e) {
			return e.receiving_interface == blocked_interface;
		}), deque.end());

	// If deque is now empty, remove the whole destination entry
	if (deque.empty()) {
		_destination_table.erase(iter);
	}
	return deque.size() < before;
}
/*
Requests a path to the destination from the network. If
another reachable peer on the network knows a path, it
will announce it.

:param destination_hash: A destination hash as *bytes*.
:param on_interface: If specified, the path request will only be sent on this interface. In normal use, Reticulum handles this automatically, and this parameter should not be used.
*/
///*static*/ void Transport::request_path(const Bytes& destination_hash, const Interface& on_interface /*= {Type::NONE}*/, const Bytes& tag /*= {}*/, bool recursive /*= false*/) {
/*static*/ void Transport::request_path(const Bytes& destination_hash, const Interface& on_interface, const Bytes& tag /*= {}*/, bool recursive /*= false*/, const Bytes& ext /*= {}*/, bool far /*= false*/) {
	Bytes request_tag;
	if (!tag) {
		request_tag = Identity::get_random_hash();
	}
	else {
		request_tag = tag;
	}

	// RETICULUM_BEHAVIOUR.md §8: a request this node makes itself (it has
	// no tag yet) waits for its stamp, and comes back through here with it.
	// With the queue full it goes now, without one; where stamps are
	// required it does not go at all, as on Reticulum 1.6.2: nobody would
	// take it.
	if (!tag && !ext && _stamp_path_requests) {
		if (queue_path_request_stamp(destination_hash, request_tag, on_interface, false, recursive, far)) {
			flatmap_upsert(_path_requests, destination_hash, OS::time());
			return;
		}
		if (_require_stamps) {
			NOTICE("PATH-REQ-STAMP - no stamp for " + destination_hash.toHex().substr(0,8) + ", the request is not sent");
			return;
		}
	}

	Bytes path_request_data;
	if (true) {
		path_request_data = destination_hash + _identity.hash() + request_tag;
	}
	else {
		path_request_data = destination_hash + request_tag;
	}
	if (ext) {
		path_request_data += ext;
	}

	Destination path_request_dst({Type::NONE}, Type::Destination::OUT, Type::Destination::PLAIN, Type::Transport::APP_NAME, "path.request");
	Packet packet(path_request_dst, on_interface, path_request_data, Type::Packet::DATA, Type::Packet::CONTEXT_NONE, Type::Transport::BROADCAST, Type::Packet::HEADER_1);

	if (on_interface && recursive) {
// TODO
		bool queued_announces = (on_interface.announce_queue().size() > 0);
		if (queued_announces) {
			TRACE("Blocking recursive path request on " + on_interface.toString() + " due to queued announces");
			return;
		}
		else {
			double now = OS::time();
			if (now < on_interface.announce_allowed_at()) {
				TRACE("Blocking recursive path request on " + on_interface.toString() + " due to active announce cap");
				return;
			}
			else {
				uint32_t wait_time = 0;
				if ( on_interface.bitrate() > 0 && on_interface.announce_cap() > 0) {
					uint32_t tx_time = ((path_request_data.size() + Type::Reticulum::HEADER_MINSIZE)*8) / on_interface.bitrate();
					wait_time = (tx_time / on_interface.announce_cap());
				}
				const_cast<Interface&>(on_interface).announce_allowed_at(now + wait_time);
			}
		}
	}

	_outbound_far = far;
	packet.send();
	_outbound_far = false;
	flatmap_upsert(_path_requests, destination_hash, OS::time());
}

/*static*/ void Transport::request_path(const Bytes& destination_hash) {
	return request_path(destination_hash, {Type::NONE});
}

/*static*/ void Transport::path_request_handler(const Bytes& data, const Packet& packet) {
	TRACE("Transport::path_request_handler");
	if (data.size() >= 16) { WLOG(packet, "PATH-REQ for " + data.left(16).toHex().substr(0,8) + " from " + packet.receiving_interface().toString()); }
	try {
		// RETICULUM_BEHAVIOUR.md §8: a path request's data is 32, 48 or 64
		// bytes. The tag and the stamp extension are kept apart: the
		// extension goes on with the request exactly as it came.
		const size_t hash_length = Type::Identity::TRUNCATED_HASHLENGTH/8;
		NetStamp::PathRequest request;
		if (!NetStamp::parse_path_request(data.data(), data.size(), request)) {
			if (data.size() >= hash_length) {
				DEBUG("Ignoring path request of " + std::to_string(data.size()) + " bytes for " + data.left(hash_length).toHex());
			}
			return;
		}
		Bytes destination_hash = data.left(hash_length);
		//TRACE("Transport::path_request_handler: destination_hash: " + destination_hash.toHex());
		Bytes requesting_transport_instance;
		if (request.transport_id) {
			requesting_transport_instance = data.mid(hash_length, hash_length);
			//TRACE("Transport::path_request_handler: requesting_transport_instance: " + requesting_transport_instance.toHex());
		}
		Bytes tag_bytes = data.mid(request.tag - data.data(), hash_length);
		//TRACE("Transport::path_request_handler: tag_bytes: " + tag_bytes.toHex());
		Bytes ext;
		if (request.ext) {
			ext = data.mid(request.ext - data.data(), NetStamp::PR_EXT_LENGTH);
		}

		// RETICULUM_BEHAVIOUR.md §8, "Requiring stamps". Checked before the
		// tag is remembered, so that a copy without a good stamp does not
		// shut out one that has it.
		if (_require_stamps && !NetStamp::pr_stamp_valid(request.destination, request.tag, request.ext, _path_request_cost)) {
			if (_unstamped_dropped++ % 64 == 0) {
				NOTICE("STAMP-DROP - path request for " + destination_hash.toHex().substr(0,8) + " from " + packet.receiving_interface().toString()
					+ " (" + std::to_string(_unstamped_dropped) + " dropped for their stamp so far)");
			}
			return;
		}

		Bytes unique_tag = destination_hash + tag_bytes;
		//TRACE("Transport::path_request_handler: unique_tag: " + unique_tag.toHex());

		if (_discovery_pr_tags.find(unique_tag) == _discovery_pr_tags.end() &&
		    _discovery_pr_tags_prev.find(unique_tag) == _discovery_pr_tags_prev.end()) {
			// CBA ACCUMULATES
			_discovery_pr_tags.insert(unique_tag);

			// Telemetry: path_request() counts what became of it.
			++_activity.path_requests_received;
			path_request(
				destination_hash,
				false,
				packet.receiving_interface(),
				requesting_transport_instance,
				tag_bytes,
				ext
			);
		}
		else {
			NOTICE("[PKT] PATH-REQ-DUP for " + destination_hash.toHex().substr(0,8));
		}
	}
	catch (std::exception& e) {
		ERROR("Error while handling path request. The contained exception was: " + std::string(e.what()));
	}
}

/*static*/ void Transport::path_request(const Bytes& destination_hash, bool is_from_local_client, const Interface& attached_interface, const Bytes& requestor_transport_id /*= {}*/, const Bytes& tag /*= {}*/, const Bytes& ext /*= {}*/) {
	TRACE("Transport::path_request");
	bool should_search_for_unknown = false;
	std::string interface_str;

	if (attached_interface) {
		should_search_for_unknown = true;
		interface_str = " on " + attached_interface.toString();
	}

	DEBUG("Path request for destination " + destination_hash.toHex() + interface_str);

	bool destination_exists_on_local_client = false;
	if (false) {
		if (has_path(destination_hash)) {
			TRACE("Transport::path_request_handler: entry found for destination " + destination_hash.toHex());
			Interface iface = next_hop_interface(destination_hash);
			if (false) {
				destination_exists_on_local_client = true;
				// CBA ACCUMULATES
				_pending_local_path_requests.insert({destination_hash, attached_interface.get_hash()});
			}
		}
		else {
			TRACE("Transport::path_request_handler: entry not found for destination " + destination_hash.toHex());
		}
	}

	auto destination_iter = _destination_table.find(destination_hash);
	//local_destination = next((d for d in Transport.destinations if d.hash == destination_hash), None)
#if defined(DESTINATIONS_SET)
	Destination local_destination({Type::NONE});
	for (auto& destination : _destinations) {
		if (destination.hash() == destination_hash) {
			local_destination = destination;
			break;
		}
	}
    //if local_destination != None:
	if (local_destination) {
#elif defined(DESTINATIONS_MAP)
	auto iter = _destinations.find(destination_hash);
	if (iter != _destinations.end()) {
		auto& local_destination = (*iter).second;
#endif
		if (local_destination.muted()) {
			DEBUG("Not answering path request for destination " + destination_hash.toHex() + interface_str + ", destination is muted");
		}
		else if (local_destination.capped_path_responses() && attached_interface && !path_response_cap_allows(attached_interface, OS::time())) {
			DEBUG("Not answering path request for destination " + destination_hash.toHex() + interface_str + ", the interface's announce cap is in force");
		}
		else {
			local_destination.announce({Bytes::NONE}, true, attached_interface, tag);
			++_activity.path_requests_answered;
			DEBUG("Answering path request for destination " + destination_hash.toHex() + interface_str + ", destination is local to this system");
		}
	}
	else if ((true) && has_path(destination_hash)) {
		TRACE("Transport::path_request_handler: entry found for destination " + destination_hash.toHex());
		const PathEntry* entry = select_path_for(destination_hash, attached_interface);
		if (!entry) {
			TRACE("path_request: selected path expired for " + destination_hash.toHex());
			return;
		}
		const Packet& announce_packet = get_cached_packet(entry->packet_hash);
		const Bytes& next_hop = entry->next_hop;
		if (!announce_packet) {
			// Cache file missing or corrupt — remove the stale entry and bail
			WARNING("path_request: removing stale path to " + destination_hash.toHex() + " due to missing announce packet cache");
			// Remove the specific entry with the missing cache
			auto iter = _destination_table.find(destination_hash);
			if (iter != _destination_table.end()) {
				iter->second.erase(std::remove_if(iter->second.begin(), iter->second.end(),
					[&entry](const PathEntry& e) { return e.packet_hash == entry->packet_hash; }),
					iter->second.end());
				if (iter->second.empty()) _destination_table.erase(iter);
			}
			return;
		}
		const Interface& receiving_interface = find_interface_from_hash(entry->receiving_interface);

		if (requestor_transport_id && entry->next_hop == requestor_transport_id) {
				// TODO: Find a bandwidth efficient way to invalidate our
				// known path on this signal. The obvious way of signing
				// path requests with transport instance keys is quite
				// inefficient. There is probably a better way. Doing
				// path invalidation here would decrease the network
				// convergence time. Maybe just drop it?
				DEBUG("Not answering path request for destination " + destination_hash.toHex() + interface_str + ", since next hop is the requestor");
			}
			else {
				DEBUG("Answering path request for destination " + destination_hash.toHex() + interface_str + ", path is known");
				DEBUG("DIAG: PATH-RESP for " + destination_hash.toHex().substr(0,8) + interface_str);

				double now = OS::time();
				uint8_t retries = Type::Transport::PATHFINDER_R;
				uint8_t local_rebroadcasts = 0;
				bool block_rebroadcasts = true;
				// Use PathEntry.hops (correct hop count from announce, not stale wire bytes)
				uint8_t announce_hops = entry->hops;

				double retransmit_timeout = now + Type::Transport::PATH_REQUEST_GRACE;

				// This handles an edge case where a peer sends a past
				// request for a destination just after an announce for
				// said destination has arrived, but before it has been
				// rebroadcast locally. In such a case the actual announce
				// is temporarily held, and then reinserted when the path
				// request has been served to the peer.
				auto announce_iter = _announce_table.find(announce_packet.destination_hash());
				if (announce_iter != _announce_table.end()) {
					AnnounceEntry& held_entry = (*announce_iter).second;
					// CBA ACCUMULATES
					_held_announces.insert({announce_packet.destination_hash(), held_entry});
					// BUG FIX: Must erase old entry before insert(),
					// since std::map::insert() is a no-op when key exists.
					_announce_table.erase(announce_iter);
				}

				AnnounceEntry announce_entry(
					now,
					retransmit_timeout,
					retries,
					next_hop,
					announce_hops,
					announce_packet,
					local_rebroadcasts,
					block_rebroadcasts,
					attached_interface
				);
				// CBA ACCUMULATES
				_announce_table.insert({announce_packet.destination_hash(), announce_entry});
				++_activity.path_requests_answered;
			}
		}
	else if (should_search_for_unknown) {
		TRACE("Transport::path_request_handler: searching for unknown path to " + destination_hash.toHex());
		// Telemetry: passed on now, or waiting on the one passed on before.
		++_activity.path_requests_forwarded;
		auto waiting = flatmap_find(_discovery_path_requests, destination_hash);
		if (waiting != _discovery_path_requests.end()) {
			remember_asker(destination_hash, attached_interface);
			DEBUG("There is already a waiting path request for destination " + destination_hash.toHex() + " on behalf of path request" + interface_str);
		}
		else {
			// Forward path request on all interfaces.
			// Only skip same-interface forwarding for point-to-point
			// interfaces (backbone) — echoing back to the sender on a
			// point-to-point link is just noise.  Broadcast interfaces
			// (LoRa) reach different nodes when retransmitted, and any
			// echo is already caught by _discovery_path_requests /
			// _discovery_pr_tags dedup.
			DEBUG("Attempting to discover unknown path to destination " + destination_hash.toHex() + " on behalf of path request" + interface_str);

#if defined(FIREWALL_MODE)
			// Track this destination in Whitelist 2 so the path
			// response announce from the backbone will be allowed through
			wl2_push(destination_hash);
#endif

#if defined(FIREWALL_MODE)
			// A path request from a LAN-side device always goes out; only
			// one from the backbone waits for a slow interface's announce
			// cap (RETICULUM_BEHAVIOUR.md §7).
			const bool recursive = attached_interface.is_backbone();
#else
			const bool recursive = true;
#endif

			// RETICULUM_BEHAVIOUR.md §8: a request that came with a stamp
			// goes on with it. One without, from a LAN-side device, waits
			// for a stamp of ours; with the queue full, and from the
			// backbone, it goes on as it came.
			const bool ours_to_stamp = _stamp_path_requests && !attached_interface.is_backbone()
				&& NetStamp::pr_is_unstamped(ext ? ext.data() : nullptr);
			// RETICULUM_BEHAVIOUR.md §11: a request another transport node
			// passed on names it, and whoever asked is beyond it: far. One
			// straight from an end device (a client on Bluetooth or LAN, a
			// LoRa device that is no transport) names none, and is near.
			const bool far = requestor_transport_id.size() > 0;
			if (!ours_to_stamp || !queue_path_request_stamp(destination_hash, tag, attached_interface, true, recursive, far)) {
				forward_path_request(destination_hash, attached_interface, tag, recursive, ext, far);
			}

			remember_asker(destination_hash, attached_interface);
		}
	}
	else {
		DEBUG("Ignoring path request for destination " + destination_hash.toHex() + interface_str + ", no path known");
	}
}

// Passes a path request on to every interface but, on the backbone, the one it
// came from, under this node's transport id and with the tag, and the stamp
// extension if any, that it had.
/*static*/ void Transport::forward_path_request(const Bytes& destination_hash, const Interface& attached_interface, const Bytes& tag, bool recursive, const Bytes& ext, bool far /*= false*/) {
#if defined(INTERFACES_SET)
	for (const Interface& interface : _interfaces) {
#elif defined(INTERFACES_LIST)
	for (Interface& interface : _interfaces) {
#elif defined(INTERFACES_MAP)
	for (auto& [hash, interface] : _interfaces) {
#endif
		if (interface == attached_interface && interface.is_backbone()) {
			TRACE("Transport::path_request: not requesting path back to sender on backbone " + interface.toString());
		} else {
			TRACE("Transport::path_request: requesting path on interface " + interface.toString());
			request_path(destination_hash, interface, tag, recursive, ext, far);
		}
	}
}

// RETICULUM_BEHAVIOUR.md §8: puts a path request in the queue for a stamp.
// False when it has to go without one: the queue is full, or the tag is not
// one a stamp can be made over.
/*static*/ bool Transport::queue_path_request_stamp(const Bytes& destination_hash, const Bytes& tag, const Interface& interface, bool forward, bool recursive, bool far /*= false*/) {
	if (destination_hash.size() != NetStamp::HASH_LENGTH || tag.size() != NetStamp::HASH_LENGTH) { return false; }
	for (uint8_t i = 0; i < _path_request_stamp_job_count; i++) {
		const PathRequestStampJob& job = _path_request_stamp_jobs[i];
		// One request of ours for a destination, to the same interfaces, is
		// enough; so is one copy of a request passed on.
		if (job.destination_hash == destination_hash && job.forward == forward
		    && (forward ? job.tag == tag : job.interface == interface)) {
			return true;
		}
	}
	if (_path_request_stamp_job_count >= PATH_REQUEST_STAMP_JOBS) {
		NOTICE("PATH-REQ-STAMP - queue full, " + destination_hash.toHex().substr(0,8) + " goes without a stamp");
		return false;
	}
	PathRequestStampJob& job = _path_request_stamp_jobs[_path_request_stamp_job_count++];
	job.destination_hash = destination_hash;
	job.tag = tag;
	job.interface = interface;
	job.forward = forward;
	job.recursive = recursive;
	job.far = far;
	job.queued = OS::time();
	return true;
}

// RETICULUM_BEHAVIOUR.md §8: one slice of stamp work per loop() pass. A path
// request waiting for its stamp comes before an announce stamp: someone is
// waiting for the first, and the second takes minutes either way.
/*static*/ void Transport::work_on_stamps() {
	// The node's own announce stamps and LAN devices' path request stamps
	// take turns. Path requests used to go first every time, so a steady
	// stream of unstamped ones (about one every 0.7 s, from anyone on LoRa)
	// kept the node's own announces from ever getting their stamps.
	static bool announces_first = false;
	announces_first = !announces_first;
	if (announces_first) {
		if (!work_on_announce_stamp()) { work_on_path_request_stamp(); }
	}
	else if (!work_on_path_request_stamp()) {
		work_on_announce_stamp();
	}
}

// Runs a search for one slice. True once it has found a stamp.
static bool search_for_a_slice(NetStamp::Search& search) {
	const uint64_t slice_start = OS::ltime();
	bool found = false;
	do {
		found = search.run(STAMP_CANDIDATES_PER_LOOK);
	} while (!found && (OS::ltime() - slice_start) < STAMP_SLICE_MS);
	return found;
}

// A slice of work on the stamp the first queued path request waits for.
// False when no path request is waiting.
/*static*/ bool Transport::work_on_path_request_stamp() {
	if (_path_request_stamp_job_count == 0) { return false; }
	PathRequestStampJob& job = _path_request_stamp_jobs[0];
	bool done = false;

	// A path learnt since the request was queued has answered it (a waiting
	// request is answered from the announce): sending it now would spend
	// airtime on a question already answered.
	bool answered = false;
	auto paths = _destination_table.find(job.destination_hash);
	if (paths != _destination_table.end()) {
		const double now = OS::time();
		for (const auto& entry : paths->second) {
			if (!entry.is_expired(now) && entry.timestamp >= job.queued) { answered = true; break; }
		}
	}

	if (answered) {
		NOTICE("PATH-REQ-STAMP - " + job.destination_hash.toHex().substr(0,8) + " answered while waiting for its stamp, not sent");
		done = true;
	}
	else if (OS::time() > job.queued + Type::Transport::PATH_REQUEST_TIMEOUT) {
		// Whoever asked has stopped waiting.
		NOTICE("PATH-REQ-STAMP - gave up on " + job.destination_hash.toHex().substr(0,8) + " after " + std::to_string((unsigned long)_path_request_stamp_search.tried()) + " tries");
		done = true;
	}
	else {
		if (!_path_request_stamp_search.running() && !_path_request_stamp_search.found()) {
			uint8_t material[NetStamp::PR_MATERIAL_LENGTH];
			NetStamp::pr_material(material, job.destination_hash.data(), job.tag.data());
			const Bytes seed = Cryptography::random(NetStamp::STAMP_LENGTH);
			_path_request_stamp_search.begin(material, sizeof(material), _path_request_stamp_value, seed.data());
		}
		if (search_for_a_slice(_path_request_stamp_search)) {
			uint8_t ext[NetStamp::PR_EXT_LENGTH];
			NetStamp::write_pr_ext(ext, _path_request_stamp_search.stamp());
			NOTICE("PATH-REQ-STAMP - " + job.destination_hash.toHex().substr(0,8) + " stamped after " + std::to_string((unsigned long)_path_request_stamp_search.tried())
				+ " tries, " + std::to_string((int)((OS::time() - job.queued) * 1000)) + " ms");
			// Copies: sending may queue another job and move this one.
			const PathRequestStampJob ready = job;
			const Bytes ready_ext(ext, sizeof(ext));
			if (ready.forward) {
				forward_path_request(ready.destination_hash, ready.interface, ready.tag, ready.recursive, ready_ext, ready.far);
			}
			else {
				request_path(ready.destination_hash, ready.interface, ready.tag, ready.recursive, ready_ext, ready.far);
			}
			done = true;
		}
	}

	if (done) {
		_path_request_stamp_search.stop();
		for (uint8_t i = 1; i < _path_request_stamp_job_count; i++) {
			_path_request_stamp_jobs[i - 1] = _path_request_stamp_jobs[i];
		}
		_path_request_stamp_jobs[--_path_request_stamp_job_count] = PathRequestStampJob();
	}
	return true;
}

// RETICULUM_BEHAVIOUR.md §8: writes the extension that ends an announce of
// this destination. False while the destination has no stamp: the announce
// then goes without, and, unless it answers a path request, is made again
// with the same app data once the stamp is there.
/*static*/ bool Transport::announce_stamp(const Destination& destination, const Bytes& app_data, bool path_response, uint8_t* ext, bool* coming /*= nullptr*/) {
	if (coming) { *coming = false; }
	if (!_stamp_announces) { return false; }
	const Bytes& destination_hash = destination.hash();
	AnnounceStamp* entry = nullptr;
	for (uint8_t i = 0; i < _announce_stamp_count; i++) {
		if (_announce_stamps[i].destination_hash == destination_hash) { entry = &_announce_stamps[i]; }
	}
	if (!entry) {
		uint8_t material[NetStamp::DESTINATION_MATERIAL_LENGTH];
		if (_announce_stamp_count >= ANNOUNCE_STAMPS || !destination.stamp_material(material)) {
			DEBUG("ANNOUNCE-STAMP - none for " + destination_hash.toHex().substr(0,8));
			return false;
		}
		entry = &_announce_stamps[_announce_stamp_count++];
		entry->destination_hash = destination_hash;
		// A stamp kept from an earlier run serves if it still meets the
		// value stamps are made for now.
		if (_load_stamp && _load_stamp(destination_hash, entry->stamp)
		    && NetStamp::valid(material, sizeof(material), entry->stamp, NetStamp::STAMP_LENGTH, _announce_stamp_value)) {
			entry->state = AnnounceStamp::READY;
			NOTICE("ANNOUNCE-STAMP - " + destination_hash.toHex().substr(0,8) + " has its stamp from an earlier run");
		}
	}
	if (entry->state == AnnounceStamp::WANTED && !path_response) {
		entry->announce_again = true;
		entry->app_data = app_data;
	}
	if (coming) { *coming = (entry->state == AnnounceStamp::WANTED); }
	if (entry->state != AnnounceStamp::READY) { return false; }
	NetStamp::write_announce_ext(ext, entry->stamp, ANNOUNCED_LINK_COST);
	return true;
}

// What the announce stamp of one of this node's destinations is made over.
// False when the destination is no longer registered.
/*static*/ bool Transport::announce_stamp_material(const Bytes& destination_hash, uint8_t* material) {
#if defined(DESTINATIONS_SET)
	for (auto& destination : _destinations) {
		if (destination.hash() == destination_hash) { return destination.stamp_material(material); }
	}
	return false;
#elif defined(DESTINATIONS_MAP)
	auto iter = _destinations.find(destination_hash);
	return iter != _destinations.end() && (*iter).second.stamp_material(material);
#endif
}

// A slice of work on the stamp of the first destination that has none.
/*static*/ uint8_t Transport::announce_stamps_ready() {
	uint8_t ready = 0;
	for (uint8_t i = 0; i < _announce_stamp_count; i++) {
		if (_announce_stamps[i].state == AnnounceStamp::READY) { ready++; }
	}
	return ready;
}

// A slice of work on the first announce stamp wanted. False when none is.
/*static*/ bool Transport::work_on_announce_stamp() {
	if (_announce_stamp_searching < 0) {
		for (uint8_t i = 0; i < _announce_stamp_count && _announce_stamp_searching < 0; i++) {
			if (_announce_stamps[i].state == AnnounceStamp::WANTED) { _announce_stamp_searching = i; }
		}
		if (_announce_stamp_searching < 0) { return false; }
		AnnounceStamp& entry = _announce_stamps[_announce_stamp_searching];
		uint8_t material[NetStamp::DESTINATION_MATERIAL_LENGTH];
		const Bytes seed = Cryptography::random(NetStamp::STAMP_LENGTH);
		if (!announce_stamp_material(entry.destination_hash, material)
		    || !_announce_stamp_search.begin(material, sizeof(material), _announce_stamp_value, seed.data())) {
			// The destination has gone. Its announces, should it come
			// back, go without a stamp.
			entry.state = AnnounceStamp::NONE_TO_MAKE;
			entry.announce_again = false;
			entry.app_data.clear();
			_announce_stamp_searching = -1;
			return true;
		}
		_announce_stamp_search_started = OS::time();
		NOTICE("ANNOUNCE-STAMP - making one for " + entry.destination_hash.toHex().substr(0,8) + " at value " + std::to_string(_announce_stamp_value / 256.0).substr(0,5)
			+ ", a slice per loop pass");
	}

	if (!search_for_a_slice(_announce_stamp_search)) { return true; }

	AnnounceStamp& entry = _announce_stamps[_announce_stamp_searching];
	memcpy(entry.stamp, _announce_stamp_search.stamp(), NetStamp::STAMP_LENGTH);
	entry.state = AnnounceStamp::READY;
	NOTICE("ANNOUNCE-STAMP - " + entry.destination_hash.toHex().substr(0,8) + " stamped after " + std::to_string((unsigned long long)_announce_stamp_search.tried())
		+ " tries, " + std::to_string((int)(OS::time() - _announce_stamp_search_started)) + " s");
	_announce_stamp_search.stop();
	_announce_stamp_searching = -1;
	if (_save_stamp) { _save_stamp(entry.destination_hash, entry.stamp); }

	if (entry.announce_again) {
		entry.announce_again = false;
		const Bytes app_data = entry.app_data;
		entry.app_data.clear();
#if defined(DESTINATIONS_SET)
		for (auto& destination : _destinations) {
			if (destination.hash() == entry.destination_hash) {
				NOTICE("ANNOUNCE-STAMP - announcing " + entry.destination_hash.toHex().substr(0,8) + " again, with its stamp");
				Destination(destination).announce(app_data);
				break;
			}
		}
#elif defined(DESTINATIONS_MAP)
		auto iter = _destinations.find(entry.destination_hash);
		if (iter != _destinations.end()) {
			NOTICE("ANNOUNCE-STAMP - announcing " + entry.destination_hash.toHex().substr(0,8) + " again, with its stamp");
			(*iter).second.announce(app_data);
		}
#endif
	}
	return true;
}

/*static*/ uint64_t Transport::announce_emitted(const Packet& packet) {
	Bytes random_blob = packet.data().mid(RNS::Type::Identity::KEYSIZE/8+RNS::Type::Identity::NAME_HASH_LENGTH/8, 10);
	// A cached announce read back from flash may be cut short.
	if (random_blob.size() == 10) {
		return OS::from_bytes_big_endian(random_blob.data() + 5, 5);
	}
	return 0;
}

// RETICULUM_BEHAVIOUR.md §7: relayed announces get at most ANNOUNCE_CAP
// percent of a slow interface's airtime.
static const uint32_t ANNOUNCE_CAP_BELOW_BITRATE = 50000;  // bps
// At 2% LoRa sends about one relayed announce a minute, so a longer queue
// would only hold announces gone stale, in RAM this node is short of.
static const size_t ANNOUNCE_QUEUE_LIMIT = 64;

// How long sending this many bytes keeps an interface's announce cap busy:
// the airtime over the cap's share. Nothing when either is unknown.
static double cap_busy_for(const Interface& interface, size_t bytes) {
	if (interface.bitrate() == 0 || interface.announce_cap() <= 0) { return 0; }
	const double airtime = (double)(bytes * 8) / (double)interface.bitrate();
	return airtime / interface.announce_cap();
}

// Whether an interface has a cap at all: a slow one, with its bitrate and
// its cap known.
static bool cap_applies(const Interface& interface) {
	return interface.bitrate() > 0 && interface.bitrate() < ANNOUNCE_CAP_BELOW_BITRATE && interface.announce_cap() > 0;
}

/*static*/ bool Transport::announce_cap_allows(const Interface& interface, const Packet& announce, double now) {
	const bool capped = announce.hops() > 0 && cap_applies(interface);
	if (!capped) { return true; }

	Interface& slow = const_cast<Interface&>(interface);
	std::list<RNS::AnnounceEntry>& waiting = slow.announce_queue();
	if (waiting.empty() && now > slow.announce_allowed_at()) {
		slow.announce_allowed_at(now + cap_busy_for(slow, announce.raw().size()));
		return true;
	}

	const Bytes& destination = announce.destination_hash();
	auto queued = std::find_if(waiting.begin(), waiting.end(),
	                           [&](const RNS::AnnounceEntry& entry) { return entry._destination == destination; });
	if (queued != waiting.end()) {
		// One per destination: a newer announce takes the queued one's place.
		const uint64_t emitted = announce_emitted(announce);
		if (emitted > queued->_emitted) {
			*queued = RNS::AnnounceEntry(destination, now, announce.hops(), emitted, announce.raw());
		}
	}
	else if (waiting.size() < ANNOUNCE_QUEUE_LIMIT) {
		RNS::AnnounceEntry entry(destination, now, announce.hops(), announce_emitted(announce), announce.raw());
		slow.add_announce(entry);
		DEBUG("Announce cap: " + destination.toHex().substr(0,8) + " waits on " + slow.toString() + " (" + std::to_string(waiting.size()) + " waiting)");
	}
	else {
		DEBUG("Announce cap: " + destination.toHex().substr(0,8) + " dropped, " + slow.toString() + "'s queue is full");
	}
	return false;
}

// RETICULUM_BEHAVIOUR.md §7, "Answers kept to the cap": whether an answer
// to a path request, of a destination that keeps its answers to the cap
// (Destination::capped_path_responses()), may go on the interface now. Not
// where the cap is in force: announces waiting, or its time not yet come.
/*static*/ bool Transport::path_response_cap_allows(const Interface& interface, double now) {
	if (!cap_applies(interface)) { return true; }
	return interface.announce_queue().empty() && now > interface.announce_allowed_at();
}

// Such an answer went: the cap's time moves on, as for a relayed announce.
/*static*/ void Transport::path_response_cap_used(const Interface& interface, size_t bytes, double now) {
	if (!cap_applies(interface)) { return; }
	const double busy_until = now + cap_busy_for(interface, bytes);
	if (busy_until > interface.announce_allowed_at()) {
		const_cast<Interface&>(interface).announce_allowed_at(busy_until);
	}
}

// RETICULUM_BEHAVIOUR.md §7, from jobs(): each interface whose cap has
// cleared sends one queued announce.
/*static*/ void Transport::process_announce_queues() {
	const double now = OS::time();
	for (auto& [hash, interface] : _interfaces) {
		std::list<RNS::AnnounceEntry>& waiting = interface.announce_queue();
		if (waiting.empty() || now < interface.announce_allowed_at()) { continue; }

		waiting.remove_if([now](const RNS::AnnounceEntry& entry) {
			return now > entry._time + Type::Reticulum::QUEUED_ANNOUNCE_LIFE;
		});
		if (waiting.empty()) { continue; }

		// Fewest hops first; among those, the one queued earliest.
		auto next = std::min_element(waiting.begin(), waiting.end(), [](const RNS::AnnounceEntry& a, const RNS::AnnounceEntry& b) {
			return a._hops != b._hops ? a._hops < b._hops : a._time < b._time;
		});
		interface.announce_allowed_at(now + cap_busy_for(interface, next->_raw.size()));
		const Bytes raw = next->_raw;
		DEBUG("Announce cap: sending " + next->_destination.toHex().substr(0,8) + " on " + interface.toString() + " (" + std::to_string(waiting.size() - 1) + " left)");
		const bool far = next->_hops > 1;   // an announce for a destination more than one hop away
		waiting.erase(next);
		transmit(interface, raw, far);
	}
}

/*static*/ void Transport::drop_announce_queues() {
	for (auto& [hash, interface] : _interfaces) {
		std::list<RNS::AnnounceEntry>& queue = interface.announce_queue();
		if (!queue.empty()) {
			DEBUG("Dropping " + std::to_string(queue.size()) + " queued announces on " + interface.toString());
			queue.clear();
		}
	}
}

/*static*/ void Transport::write_packet_hashlist() {
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
// TODO

#endif
}

//#define CUSTOM 1

/*static*/ bool Transport::read_path_table() {
	DEBUG("Transport::read_path_table");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	char destination_table_path[Type::Reticulum::FILEPATH_MAXSIZE];
	OS::join_path(destination_table_path, sizeof(destination_table_path), Reticulum::_storagepath, "destination_table");
	if (!_owner.is_connected_to_shared_instance() && OS::file_exists(destination_table_path)) {
		try {
#if CUSTOM
TRACEF("Transport::start: buffer capacity %d bytes", Persistence::_buffer.capacity());
			if (RNS::Utilities::OS::read_file(destination_table_path, Persistence::_buffer) > 0) {
				TRACEF("Transport::start: read: %d bytes", Persistence::_buffer.size());
#ifndef NDEBUG
				// CBA DEBUG Dump path table
TRACEF("Transport::start: buffer addr: 0x%X", Persistence::_buffer.data());
TRACEF("Transport::start: buffer size %d bytes", Persistence::_buffer.size());
				//TRACE("SERIALIZED: destination_table");
				//TRACE(Persistence::_buffer.toString());
#endif
#ifdef USE_MSGPACK
				DeserializationError error = deserializeMsgPack(Persistence::_document, Persistence::_buffer.data());
#else
				DeserializationError error = deserializeJson(Persistence::_document, Persistence::_buffer.data());
#endif
				TRACEF("Transport::start: doc size: %d bytes", Persistence::_buffer.size());
				if (!error) {
					// Calculate crc for dirty-checking before write
					_destination_table_crc = Crc::crc32(0, Persistence::_buffer.data(), Persistence::_buffer.size());
					_destination_table = Persistence::_document.as<std::map<Bytes, std::deque<PathEntry>>>();
#else	// CUSTOM
				// Calculate crc for dirty-checking before write
				if (Persistence::deserialize(_destination_table, destination_table_path, _destination_table_crc) > 0) {
#endif	// CUSTOM

					TRACEF("Transport::start: successfully deserialized path table with %d entries", _destination_table.size());
					std::vector<Bytes> invalid_paths;
					double now = OS::time();
					for (auto& [destination_hash, deque] : _destination_table) {
						// Remove individual entries with missing packet cache or interface
						deque.erase(std::remove_if(deque.begin(), deque.end(),
							[](PathEntry& entry) {
								Interface iface = find_interface_from_hash(entry.receiving_interface);
								Packet pkt = get_cached_packet(entry.packet_hash);
								if (!iface || !pkt) {
									return true; // remove — interface or cache missing
								}
								// A damaged cached announce (a file cut short, or
								// worn flash) cannot answer a path request either.
								if (pkt.data().size() < (size_t)(Type::Identity::KEYSIZE/8 + Type::Identity::NAME_HASH_LENGTH/8 +
								                                 Type::Identity::RANDOM_HASH_LENGTH/8 + Type::Identity::SIGLENGTH/8)) {
									return true; // remove — not a whole announce
								}
								// Drop paths through interfaces that have no connected
								// clients at boot.  TCP client connections don't survive
								// reboots, so saved paths through LocalTcpInterface are
								// dead until the client reconnects and re-announces.
								if (!iface.isConnected()) {
									return true; // remove — no clients connected
								}
								return false;
							}), deque.end());
						if (deque.empty()) {
							invalid_paths.push_back(destination_hash);
						}
						// Reset timestamps to boot time minus staleness threshold.
						// Without NTP, saved timestamps are seconds-since-boot from
						// a previous session and are meaningless after reboot.
						// Starting stale causes the first packet to each destination
						// to hedge immediately, firing a path_request to revalidate.
						double stale_time = now - (double)Type::Transport::PATH_STALE_THRESHOLD - 1.0;
						for (auto& entry : deque) {
							entry.timestamp = stale_time;
							// When the announce was emitted is not saved with
							// the route: it comes from the cached announce, and
							// so does its random blob, for the destination's
							// history, as Reticulum keeps them with its path
							// (RETICULUM_BEHAVIOUR.md §16). Without them the
							// route of the newest announce is not known, and
							// any announce heard after the restart is taken.
							const Packet announce = get_cached_packet(entry.packet_hash);
							entry.emitted = announce_emitted(announce);
							_announce_history[destination_hash].add(
								announce.data().mid(Type::Identity::KEYSIZE/8 + Type::Identity::NAME_HASH_LENGTH/8, Type::Identity::RANDOM_HASH_LENGTH/8),
								entry.emitted, announce.context() != Type::Packet::PATH_RESPONSE);
						}
					}
					for (const auto& destination_hash : invalid_paths) {
						_destination_table.erase(destination_hash);
					}

					// Enforce maxsize on loaded paths (trim lowest-score if over limit)
					if (_destination_table.size() > _path_table_maxsize) {
						DEBUGF("Transport::start: trimming loaded path table from %d to %d entries", _destination_table.size(), _path_table_maxsize);
						cull_path_table();
					}

#ifdef FIREWALL_MODE
					// The firewall's whitelist of local devices is kept in memory
					// only (RETICULUM_BEHAVIOUR.md §12). A route restored here
					// that was learned on LoRa or the local TCP server came from
					// a local device's announce, which put its destination on
					// that list before the restart; it goes back on now. Without
					// it the backbone could not reach those devices until each
					// announced again, up to hours later.
					{
						unsigned seeded = 0;
						for (const auto& [destination_hash, deque] : _destination_table) {
							for (const auto& entry : deque) {
								Interface iface = find_interface_from_hash(entry.receiving_interface);
								if (iface && is_trusted_local_interface(iface)) {
									wl1_push(destination_hash);
									++seeded;
									break;
								}
							}
						}
						NOTICEF("WL#1 from the restored path table: %u local destinations", seeded);
					}
#endif

					// Memory diagnostic after path table load
					size_t total_entries = 0;
					for (const auto& [hash, deque] : _destination_table) {
						total_entries += deque.size();
					}
					DEBUGF("Transport::start: path table: %d dests, %d total entries",
						_destination_table.size(), total_entries);

					return true;
				}
				else {
					TRACE("Transport::start: failed to deserialize");
				}
#if CUSTOM
			}
			else {
				TRACE("Transport::start: destination table read failed");
			}
#else	// CUSTOM
#endif	// CUSTOM

			VERBOSEF("Loaded %d valid path table entries from storage", _destination_table.size());

		}
		catch (std::exception& e) {
			ERRORF("Could not load destination table from storage, the contained exception was: %s", e.what());
		}
	}
#endif
	return false;
}

/*static*/ bool Transport::write_path_table() {
	DEBUG("Transport::write_path_table");

	if (Transport::_owner.is_connected_to_shared_instance()) {
		return true;
	}

	bool success = false;
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	if (_saving_path_table) {
		double wait_interval = 0.2;
		double wait_timeout = 5;
		double wait_start = OS::time();
		while (_saving_path_table) {
			OS::sleep(wait_interval);
			if (OS::time() > (wait_start + wait_timeout)) {
				ERROR("Could not save path table to storage, waiting for previous save operation timed out.");
				return false;
			}
		}
	}

	try {
		_saving_path_table = true;
		double save_start = OS::time();
		DEBUGF("Saving %d path table entries to storage...", _destination_table.size());

		// Enforce maxpersist: create a trimmed copy for serialization
		// keeping only the least stale destinations (path_staleness()), the
		// ones a full table would keep longest. By bitrate over hops alone, a
		// neighbour unheard for most of a day was kept over one just heard
		// a hop further away.
		std::map<Bytes, std::deque<PathEntry>> persist_table;
		if (_destination_table.size() <= _path_table_maxpersist) {
			persist_table = _destination_table;
		}
		else {
			double now = OS::time();
			std::vector<std::pair<Bytes, double>> scored;
			for (auto& [dest_hash, deque] : _destination_table) {
				double last = -1;
				uint8_t hops = 255;
				for (const auto& entry : deque) {
					if (entry.is_expired(now)) continue;
					if (entry.timestamp > last) last = entry.timestamp;
					if (entry.hops < hops) hops = entry.hops;
				}
				if (last < 0) continue;
				scored.push_back({dest_hash, path_staleness(now - last, hops)});
			}
			std::sort(scored.begin(), scored.end(),
				[](const std::pair<Bytes, double>& a, const std::pair<Bytes, double>& b) { return a.second < b.second; });
			for (size_t i = 0; i < _path_table_maxpersist && i < scored.size(); i++) {
				auto iter = _destination_table.find(scored[i].first);
				if (iter != _destination_table.end()) {
					persist_table.insert(*iter);
				}
			}
			DEBUGF("Trimmed path table from %d to %d destinations for persistence", _destination_table.size(), persist_table.size());
		}

		// read_path_table() restores a persisted path only if its announce is
		// on flash, so write those before the table that refers to them.
		for (const auto& [destination_hash, deque] : persist_table) {
			for (const auto& entry : deque) {
				persist_cached_announce(entry.packet_hash);
			}
		}
#if CUSTOM
		{
			Persistence::_document.set(persist_table);
			TRACEF("Transport::write_path_table: doc size %d bytes", Persistence::_document.memoryUsage());

			//size_t size = 8192;
			size_t size = Persistence::_buffer.capacity();
TRACE("Transport::write_path_table: obtaining buffer size " + std::to_string(size) + " bytes");
			uint8_t* buffer = Persistence::_buffer.writable(size);
TRACE("Transport::write_path_table: buffer addr: " + std::to_string((long)buffer));
#ifdef USE_MSGPACK
			size_t length = serializeMsgPack(Persistence::_document, buffer, size);
#else
			size_t length = serializeJson(Persistence::_document, buffer, size);
#endif
			TRACEF("Transport::write_path_table: serialized %d bytes", length);
			if (length < size) {
				Persistence::_buffer.resize(length);
			}
		}
		if (Persistence::_buffer.size() > 0) {
			char destination_table_path[Type::Reticulum::FILEPATH_MAXSIZE];
			OS::join_path(destination_table_path, sizeof(destination_table_path), Reticulum::_storagepath, "destination_table");
#ifndef NDEBUG
			// CBA DEBUG Dump path table
TRACE("Transport::write_path_table: buffer addr: " + std::to_string((long)Persistence::_buffer.data()));
TRACE("Transport::write_path_table: buffer size " + std::to_string(Persistence::_buffer.size()) + " bytes");
			//TRACE("SERIALIZED: destination_table");
			//TRACE(Persistence::_buffer.toString());
#endif
			// Check crc to see if data has changed before writing
			uint32_t crc = Crc::crc32(0, Persistence::_buffer.data(), Persistence::_buffer.size());
			if (_destination_table_crc > 0 && crc == _destination_table_crc) {
				TRACE("Transport::write_path_table: no change detected, skipping write");
			}
			else if (RNS::Utilities::OS::write_file(destination_table_path, Persistence::_buffer) == Persistence::_buffer.size()) {
				TRACEF("Transport::write_path_table: wrote %d entries, %d bytes", _destination_table.size(), Persistence::_buffer.size());
				_destination_table_crc = crc;
				success = true;

#ifndef NDEBUG
				// CBA DEBUG Dump path table
				//TRACE("FILE: destination_table");
				//if (OS::read_file("/destination_table", Persistence::_buffer) > 0) {
				//	TRACE(Persistence::_buffer.toString());
				//}
#endif
			}
			else {
				TRACE("Transport::write_path_table: write failed");
			}
		}
		else {
			TRACE("Transport::write_path_table: failed to serialize");
		}
#else	// CUSTOM
		uint32_t crc = Persistence::crc(persist_table);
		if (_destination_table_crc > 0 && crc == _destination_table_crc) {
			TRACE("Transport::write_path_table: no change detected, skipping write");
		}
		else {
			TRACE("Transport::write_path_table: change detected, writing...");
			char destination_table_path[Type::Reticulum::FILEPATH_MAXSIZE];
			OS::join_path(destination_table_path, sizeof(destination_table_path), Reticulum::_storagepath, "destination_table");
			if (Persistence::serialize(persist_table, destination_table_path, _destination_table_crc) > 0) {
				TRACEF("Transport::write_path_table: wrote %d entries, %d bytes", persist_table.size(), Persistence::_buffer.size());
				success = true;
			}
		}
#endif	// CUSTOM

		if (success) {
			double save_time = OS::time() - save_start;
			if (save_time < 1.0) {
				//DEBUG("Saved " + std::to_string(_destination_table.size()) + " path table entries in " + std::to_string(OS::round(save_time * 1000, 1)) + " ms");
				DEBUGF("Saved %d path table entries in %d ms", _destination_table.size(), (int)(save_time*1000));
			}
			else {
				//DEBUG("Saved " + std::to_string(_destination_table.size()) + " path table entries in " + std::to_string(OS::round(save_time, 1)) + " s");
				DEBUGF("Saved %d path table entries in %d s", _destination_table.size(), save_time);
			}
		}
	}
	catch (std::exception& e) {
		ERRORF("Could not save path table to storage, the contained exception was: %s", e.what());
	}
#endif

	_saving_path_table = false;

	return success;
}

/*static*/ void Transport::read_tunnel_table() {
	DEBUG("Transport::read_tunnel_table");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
// TODO

#endif
}

/*static*/ void Transport::write_tunnel_table() {
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
// TODO

#endif
}

/*static*/ void Transport::persist_data() {
	TRACE("Transport::persist_data()");
	write_packet_hashlist();
	write_path_table();
	clean_cache_files();
	write_tunnel_table();
}

/*static*/ void Transport::clean_caches() {
	TRACE("Transport::clean_caches()");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	prune_announce_cache();
#endif
}

// Cached announces on flash belong to the persisted paths, and change only
// when write_path_table() runs, so the stale ones go straight after it (this
// listed the flash directory every minute before).
/*static*/ void Transport::clean_cache_files() {
	TRACE("Transport::clean_cache_files()");
#if defined(RNS_USE_FS) && defined(RNS_PERSIST_PATHS)
	// CBA Remove cached packets no longer in path list
	std::list<std::string> files = OS::list_directory(Reticulum::_cachepath);
    for (auto& file : files) {
		TRACE("Transport::clean_caches: Checking for use of cached packet " + file);
		bool found = false;
		for (auto& [destination_hash, deque] : _destination_table) {
			for (auto& entry : deque) {
				if (file.compare(entry.packet_hash.toHex()) == 0) {
					found = true;
					break;
				}
			}
			if (found) break;
		}
		if (!found) {
			TRACE("Transport::clean_caches: No matching path found, removing cached packet " + file);
			char packet_cache_path[Type::Reticulum::FILEPATH_MAXSIZE];
			OS::join_path(packet_cache_path, sizeof(packet_cache_path), Reticulum::_cachepath, file.c_str());
			OS::remove_file(packet_cache_path);
		}
	}
#endif
}

/*static*/ void Transport::clear_caches_in_memory() {
	TRACE("Transport::clear_caches_in_memory()");

	// The packet hashlist (the duplicate filter, ~4 KB) and the anti-replay
	// blobs (~1 KB) stay: clearing them freed little and let replays in.
	// What can grow large goes instead: the older half of the reverse table
	// (an entry per packet passed on, up to RNS_REVERSE_TABLE_MAX; a proof
	// that late rarely comes) and the link requests still waiting for their
	// proof (established links stay).
	if (!_reverse_table.empty()) {
		const size_t before = _reverse_table.size();
		_reverse_table.erase(_reverse_table.begin(), _reverse_table.begin() + before / 2 + (before % 2));
		DEBUGF("Transport::clear_caches_in_memory: released %d of %d reverse table entries", (int)(before - _reverse_table.size()), (int)before);
	}
	{
		size_t released = 0;
		for (auto it = _link_table.begin(); it != _link_table.end(); ) {
			if (!it->second._validated) { it = _link_table.erase(it); ++released; }
			else { ++it; }
		}
		if (released) {
			DEBUGF("Transport::clear_caches_in_memory: released %d link requests waiting for a proof", (int)released);
		}
	}

	// Clear announce rate table
	if (_announce_rate_table.size() > 0) {
		size_t before = _announce_rate_table.size();
		_announce_rate_table.clear();
		DEBUGF("Transport::clear_caches_in_memory: cleared %d announce rate entries", before);
	}

	// Clear discovery path request tags
	if (!_discovery_pr_tags.empty() || !_discovery_pr_tags_prev.empty()) {
		size_t before = _discovery_pr_tags.size() + _discovery_pr_tags_prev.size();
		_discovery_pr_tags.clear();
		_discovery_pr_tags_prev.clear();
		DEBUGF("Transport::clear_caches_in_memory: cleared %d discovery PR tags", before);
	}

	// The answers to path requests the node's own destinations keep
#if defined(DESTINATIONS_SET)
	for (auto& destination : _destinations) { Destination(destination).clear_path_responses(); }
#elif defined(DESTINATIONS_MAP)
	for (auto& [hash, destination] : _destinations) { destination.clear_path_responses(); }
#endif

	cull_path_table();
}

/*static*/ void Transport::dump_stats() {

	OS::dump_heap_stats();

	size_t mem_used = OS::heap_size() - OS::heap_available();
	size_t flash_used = OS::storage_size() - OS::storage_available();

	if (_last_memory == 0) {
		_last_memory = mem_used;
	}
	if (_last_flash == 0) {
		_last_flash = flash_used;
	}

	// memory
	// storage
	// _destinations
	// _destination_table
	// _reverse_table
	// _announce_table
	// _held_announces
	HEADF(LOG_VERBOSE, "heap: %u/%u (%u%%) [%+d] flash: %u/%u (%u%%) [%+d] paths: %u dsts: %u revr: %u annc: %u held: %u", mem_used, OS::heap_size(), (int)(OS::heap_size() ? (double)mem_used / (double)OS::heap_size() * 100.0 : 0.0), mem_used - _last_memory, flash_used, OS::storage_size(), (int)(OS::storage_size() ? (double)flash_used / (double)OS::storage_size() * 100.0 : 0.0), flash_used - _last_flash, _destination_table.size(), _destinations.size(), _reverse_table.size(), _announce_table.size(), _held_announces.size());

	// _path_requests
	// _discovery_path_requests
	// _pending_local_path_requests
	// _discovery_pr_tags
	// _control_destinations
	// _control_hashes
	VERBOSEF("preqs: %u dpreqs: %u ppreqs: %u dprt: %u cdsts: %u chshs: %u", _path_requests.size(), _discovery_path_requests.size(), _pending_local_path_requests.size(), _discovery_pr_tags.size(), _control_destinations.size(), _control_hashes.size());

	// _packet_hashlist
	// _receipts
	// _link_table
	// _pending_links
	// _active_links
	// _tunnels
	uint32_t destination_path_responses = 0;
	for (auto& [destination_hash, destination] : _destinations) {
		destination_path_responses += destination.path_responses().size();
	}
	uint32_t interface_announces = 0;
	for (auto& [interface_hash, interface] : _interfaces) {
		interface_announces += interface.announce_queue().size();
	}
	VERBOSEF("phl: %u rcp: %u lt: %u pl: %u al: %u tun: %u", _packet_hashlist.size(), _receipts.size(), _link_table.size(), _pending_links.size(), _active_links.size(), _tunnels.size());
	VERBOSEF("bla: %u bma: %u", _firewall_local_addresses.size(), _firewall_mentioned_addresses.size());
	VERBOSEF("pin: %u pout: %u padd: %u dpr: %u ikd: %u ia: %u\r\n", _packets_received, _packets_sent, _destinations_added, destination_path_responses, Identity::_known_destinations.size(), interface_announces);
	dump_paths(OS::time());

	_last_memory = mem_used;
	_last_flash = flash_used;

}

// Distance and age bands of dump_paths().
static uint8_t path_hop_bucket(uint8_t hops) {
	return hops <= 1 ? 0 : hops <= 3 ? 1 : hops <= 6 ? 2 : hops <= 12 ? 3 : 4;
}
static uint8_t path_age_bucket(double age) {
	return age < 1800 ? 0 : age < 7200 ? 1 : age < 21600 ? 2 : 3;
}

/*static*/ void Transport::dump_paths(double now) {
	if (RNS::loglevel() < LOG_VERBOSE || now - _paths_last_summary < 600) return;
	_paths_last_summary = now;

	// Each destination counts once: its nearest live route and the last time
	// any of its routes was heard or used.
	uint32_t by_hops[5] = {0, 0, 0, 0, 0};
	uint32_t by_age[4] = {0, 0, 0, 0};
	uint32_t near_by_age[4] = {0, 0, 0, 0};
	uint32_t routes = 0, wan = 0;
	for (const auto& [dest_hash, deque] : _destination_table) {
		uint8_t hops = 255;
		double last = 0;
		bool from_wan = false;
		for (const auto& entry : deque) {
			if (entry.hops < hops) hops = entry.hops;
			if (entry.timestamp > last) last = entry.timestamp;
			Interface iface = find_interface_from_hash(entry.receiving_interface);
			if (iface && is_backbone_interface(iface)) from_wan = true;
		}
		routes += deque.size();
		if (from_wan) ++wan;
		++by_hops[path_hop_bucket(hops)];
		++by_age[path_age_bucket(now - last)];
		if (hops <= 3) ++near_by_age[path_age_bucket(now - last)];
	}
	uint32_t evicted = 0;
	for (auto n : _paths_evicted) evicted += n;
	OS::console("[PATHS] %u of %u destinations, %u routes, %u from WAN | hops 1:%u 2-3:%u 4-6:%u 7-12:%u 13+:%u"
	            " | heard or used <30m:%u <2h:%u <6h:%u older:%u (within 3 hops: %u %u %u %u)\r\n",
	            (unsigned)_destination_table.size(), (unsigned)_path_table_maxsize, (unsigned)routes, (unsigned)wan,
	            by_hops[0], by_hops[1], by_hops[2], by_hops[3], by_hops[4],
	            by_age[0], by_age[1], by_age[2], by_age[3],
	            near_by_age[0], near_by_age[1], near_by_age[2], near_by_age[3]);
	OS::console("[PATHS] last 10 min: %u new, %u pushed out (hops 1:%u 2-3:%u 4-6:%u 7-12:%u 13+:%u), their mean age %u min;"
	            " %u announces from more than %u hops not taken\r\n",
	            (unsigned)_paths_added, (unsigned)evicted,
	            _paths_evicted[0], _paths_evicted[1], _paths_evicted[2], _paths_evicted[3], _paths_evicted[4],
	            (unsigned)(evicted ? _paths_evicted_age / evicted / 60 : 0),
	            (unsigned)_paths_refused, (unsigned)_path_table_max_hops);
	_paths_added = 0;
	_paths_refused = 0;
	_paths_evicted_age = 0;
	for (auto& n : _paths_evicted) n = 0;

	// Every route, every 30 minutes: destination:hops:minutes since heard or
	// used, W for a route learnt on the WAN side.
	if (now - _paths_last_list < 1800) return;
	_paths_last_list = now;
	uint16_t n = 0;
	for (const auto& [dest_hash, deque] : _destination_table) {
		for (const auto& entry : deque) {
			if (n % 8 == 0) OS::console("[PATHS] list:");
			Interface iface = find_interface_from_hash(entry.receiving_interface);
			OS::console(" %s:%u:%u%s", dest_hash.toHex().substr(0,8).c_str(), (unsigned)entry.hops,
			            (unsigned)((now - entry.timestamp) / 60), (iface && is_backbone_interface(iface)) ? "W" : "");
			if (++n % 8 == 0) OS::console("\r\n");
		}
	}
	if (n % 8 != 0) OS::console("\r\n");
}

/*static*/ void Transport::dump_whitelists() {
#ifdef FIREWALL_MODE
	OS::console("[WL#1] %u entries:", (unsigned)_firewall_local_addresses.size());
	for (auto& addr : _firewall_local_addresses) {
		OS::console(" %s", addr.toHex().substr(0,8).c_str());
	}
	OS::console("\r\n");
	OS::console("[WL#2] %u entries:", (unsigned)_firewall_mentioned_addresses.size());
	for (auto& addr : _firewall_mentioned_addresses) {
		OS::console(" %s", addr.toHex().substr(0,8).c_str());
	}
	OS::console("\r\n");
#endif
}

// FIREWALL_ADDRESSES.md, "Addresses the node mentions itself".
/*static*/ void Transport::firewall_mention(const Bytes& address) {
#ifdef FIREWALL_MODE
	if (_control_hashes.find(address) != _control_hashes.end()) return;
	if (wl2_push(address)) {
		NOTICE("WL#2 ADD - " + address.toHex().substr(0,8) + " (from the node)");
	}
#endif
}

/*static*/ uint32_t Transport::firewall_blocked_count() {
	return _firewall_blocked;
}

/*static*/ void Transport::exit_handler() {
	TRACE("Transport::exit_handler()");
	if (!_owner.is_connected_to_shared_instance()) {
		persist_data();
	}
}

/*static*/ Destination Transport::find_destination_from_hash(const Bytes& destination_hash) {
	TRACE("Transport::find_destination_from_hash: Searching for destination " + destination_hash.toHex());
#if defined(DESTINATIONS_SET)
	for (const Destination& destination : _destinations) {
		if (destination.get_hash() == destination_hash) {
			TRACE("Transport::find_destination_from_hash: Found destination " + destination.toString());
			return destination;
		}
	}
#elif defined(DESTINATIONS_MAP)
	auto iter = _destinations.find(destination_hash);
	if (iter != _destinations.end()) {
		TRACE("Transport::find_destination_from_hash: Found destination " + (*iter).second.toString());
		return (*iter).second;
	}
#endif

	return {Type::NONE};
}

/*static*/ void Transport::cull_path_table() {
	TRACE("Transport::cull_path_table()");
	double now = OS::time();

	// Pass 1: Remove individual expired entries from each deque
	std::vector<Bytes> empty_dests;
	for (auto& [dest_hash, deque] : _destination_table) {
		deque.erase(std::remove_if(deque.begin(), deque.end(),
			[now](const PathEntry& e) { return e.is_expired(now); }),
			deque.end());
		if (deque.empty()) {
			empty_dests.push_back(dest_hash);
		}
	}
	// Remove empty destination entries
	for (const auto& dest_hash : empty_dests) {
		_destination_table.erase(dest_hash);
	}

	// Pass 2: If still over maxsize, push out the destinations that are
	// farthest and longest unheard: the largest path_staleness() of their
	// nearest route and the last time any route was heard or used (an
	// entry's timestamp is refreshed when it forwards). By time alone, a
	// stream of distant destinations pushed out the node's neighbours
	// between two of their announces; by score (bitrate over hops) alone,
	// LoRa destinations went first however busy they were.
	if (_destination_table.size() > _path_table_maxsize) {
		struct Candidate { Bytes dest_hash; double last; uint8_t hops; double staleness; };
		std::vector<Candidate> by_age;
		by_age.reserve(_destination_table.size());
		for (auto& [dest_hash, deque] : _destination_table) {
			double last = 0;
			uint8_t hops = 255;
			for (const auto& entry : deque) {
				if (entry.timestamp > last) last = entry.timestamp;
				if (entry.hops < hops) hops = entry.hops;
			}
			by_age.push_back({dest_hash, last, hops, path_staleness(now - last, hops)});
		}
		// Stalest first; on a tie the one heard or used longest ago.
		std::sort(by_age.begin(), by_age.end(),
			[](const Candidate& a, const Candidate& b) {
				return a.staleness != b.staleness ? a.staleness > b.staleness : a.last < b.last;
			});

		uint16_t count = 0;
		for (const auto& [dest_hash, last, hops, staleness] : by_age) {
			if (_destination_table.size() <= _path_table_maxsize) break;
			VERBOSEF("[PATH-] %s hops=%u age=%us", dest_hash.toHex().substr(0,8).c_str(), (unsigned)hops, (unsigned)(now - last));
			++_paths_evicted[path_hop_bucket(hops)];
			_paths_evicted_age += now - last;
			_destination_table.erase(dest_hash);
			++count;
		}
		if (count > 0) {
			DEBUG("Removed " + std::to_string(count) + " path(s) from path table");
		}
	}

	// The announce histories of destinations with no path left go too.
	for (auto it = _announce_history.begin(); it != _announce_history.end(); ) {
		auto paths = _destination_table.find(it->first);
		if (paths == _destination_table.end() || paths->second.empty()) { it = _announce_history.erase(it); }
		else { ++it; }
	}
}
	
bool Transport::AnnounceHistory::has(const Bytes& blob) const {
	if (blob.size() != 10) return false;
	for (uint8_t i = 0; i < count; i++) {
		if (memcmp(blobs[i], blob.data(), 10) == 0) return true;
	}
	return false;
}

void Transport::AnnounceHistory::add(const Bytes& blob, uint64_t emitted, bool broadcast) {
	if (blob.size() == 10) {
		memcpy(blobs[next], blob.data(), 10);
		next = (uint8_t)((next + 1) % ANNOUNCE_HISTORY_BLOBS);
		if (count < ANNOUNCE_HISTORY_BLOBS) count++;
	}
	if (emitted > newest_emitted) newest_emitted = emitted;
	if (broadcast && emitted > newest_broadcast) newest_broadcast = emitted;
}

// Whether an announce may join its destination's paths, as Reticulum decides
// (Transport.inbound; RETICULUM_BEHAVIOUR.md §16): never one whose random
// blob was heard for it before; while the destination has a live path, only
// one emitted after the newest heard, over any number of hops. With no live
// path, any other. Two differences:
// - one emitted in the same second as the newest, over no more hops than the
//   nearest live path, is taken too: Reticulum drops it as not newer, and
//   with it the destination's announce sent right after a path response;
// - a broadcast is held against the broadcasts taken only: a path response
//   is never passed on, so a newer one does not stop the broadcast here.
// An older one was taken too when it came over no more hops, and replaced
// the pending rebroadcast of the newer: downstream got the older. The
// history goes with the destination's last path, as Reticulum's goes with
// its path entry. Records the announce when it may join.
/*static*/ bool Transport::announce_is_fresh(const Bytes& destination_hash, const Bytes& random_blob, uint64_t emitted, uint8_t hops, bool broadcast) {
	const double now = OS::time();
	auto paths = _destination_table.find(destination_hash);
	bool has_live_path = false;
	uint8_t best_hops = 0xFF;
	if (paths != _destination_table.end()) {
		for (const auto& entry : paths->second) {
			if (entry.is_expired(now)) continue;
			has_live_path = true;
			if (entry.hops < best_hops) best_hops = entry.hops;
		}
	}
	if (paths == _destination_table.end() || paths->second.empty()) {
		_announce_history.erase(destination_hash);
	}
	AnnounceHistory& history = _announce_history[destination_hash];
	if (history.has(random_blob)) {
		return false;
	}
	const uint64_t newest = broadcast ? history.newest_broadcast : history.newest_emitted;
	if (has_live_path && emitted < newest) {
		return false;
	}
	if (has_live_path && emitted == newest && hops > best_hops) {
		return false;
	}
	history.add(random_blob, emitted, broadcast);
	return true;
}

// Whether an announce is the first broadcast of one heard for its
// destination only as a path response (RETICULUM_BEHAVIOUR.md §16): its blob
// is in the destination's history, no broadcast as new has been taken, and
// it came over no more hops than the nearest live route. A path response is
// never passed on, so refused as a replay the broadcast stopped here, and
// nodes further on heard of the destination only at its next announce: a
// node that asked for a path while its neighbour waited to pass the
// announce on got the answer first, then the broadcast. Reticulum 1.6.1
// refuses it as well. Marks it taken as a broadcast when so.
/*static*/ bool Transport::first_broadcast(const Bytes& destination_hash, const Bytes& random_blob, uint64_t emitted, uint8_t hops) {
	auto history = _announce_history.find(destination_hash);
	if (history == _announce_history.end() || !history->second.has(random_blob)) return false;
	if (emitted <= history->second.newest_broadcast) return false;
	auto paths = _destination_table.find(destination_hash);
	if (paths != _destination_table.end()) {
		const double now = OS::time();
		for (const auto& entry : paths->second) {
			if (!entry.is_expired(now) && entry.hops < hops) return false;
		}
	}
	history->second.newest_broadcast = emitted;
	return true;
}

// The reverse table holds an entry per packet passed on until its proof comes
// back or 30 minutes pass. It had no cap, so a peer sending unique packets to
// a reachable destination grew it at line rate. At the cap the oldest entry
// (the table is in arrival order) makes room: a proof that late rarely comes.
#ifndef RNS_REVERSE_TABLE_MAX
#define RNS_REVERSE_TABLE_MAX 512
#endif
/*static*/ void Transport::remember_reverse(const Bytes& truncated_hash, const ReverseEntry& entry) {
	flatmap_erase(_reverse_table, truncated_hash);
	if (_reverse_table.size() >= RNS_REVERSE_TABLE_MAX) {
		_reverse_table.erase(_reverse_table.begin());
	}
	_reverse_table.push_back({truncated_hash, entry});
}

// The link table holds an entry per link request the node relays: seconds
// while it waits for the proof, up to LINK_TIMEOUT once the link is up. It had
// no cap, so a flood of link requests grew it at line rate. At the cap the
// oldest request still waiting for its proof makes room; if every entry is an
// established link, the new request is dropped (false) rather than one of them.
#ifndef RNS_LINK_TABLE_MAX
#define RNS_LINK_TABLE_MAX 256
#endif
/*static*/ bool Transport::remember_link(const Bytes& link_id, const LinkEntry& entry) {
	if (_link_table.size() >= RNS_LINK_TABLE_MAX && _link_table.find(link_id) == _link_table.end()) {
		auto oldest = _link_table.end();
		for (auto it = _link_table.begin(); it != _link_table.end(); ++it) {
			if (!it->second._validated && (oldest == _link_table.end() || it->second._timestamp < oldest->second._timestamp)) {
				oldest = it;
			}
		}
		if (oldest == _link_table.end()) {
			DEBUG("Link table full of established links, dropping link request " + link_id.toHex());
			return false;
		}
		_link_table.erase(oldest);
	}
	// CBA ACCUMULATES
	_link_table.insert({link_id, entry});
	return true;
}

/*static*/ uint16_t Transport::remove_reverse_entries(const std::vector<Bytes>& hashes) {
	uint16_t count = 0;
	for (const auto& truncated_packet_hash : hashes) {
		flatmap_erase(_reverse_table, truncated_packet_hash);
		++count;
	}
	if (count > 0) {
		TRACEF("Released %u reverse table entries", count);
	}
	return count;
}

/*static*/ uint16_t Transport::remove_links(const std::vector<Bytes>& hashes) {
	uint16_t count = 0;
	for (const auto& link_id : hashes) {
		_link_table.erase(link_id);
		++count;
	}
	if (count > 0) {
		TRACEF("Released %u links", count);
	}
	return count;
}

/*static*/ uint16_t Transport::remove_paths(const std::vector<Bytes>& hashes) {
	uint16_t count = 0;
	for (const auto& destination_hash : hashes) {
		//_destination_table.erase(destination_hash);
		remove_path(destination_hash);
		++count;
	}
	if (count > 0) {
		TRACEF("Released %u paths", count);
	}
	return count;
}

/*static*/ uint16_t Transport::remove_discovery_path_requests(const std::vector<Bytes>& hashes) {
	uint16_t count = 0;
	for (const auto& destination_hash : hashes) {
		flatmap_erase(_discovery_path_requests, destination_hash);
		++count;
		// Also clean up _discovery_pr_tags so future path requests
		// for this destination are not permanently suppressed.
		// unique_tag = destination_hash (16B) + tag_bytes (1-16B)
		for (std::set<Bytes>* tags : {&_discovery_pr_tags, &_discovery_pr_tags_prev}) {
			for (auto it = tags->begin(); it != tags->end(); ) {
				if (it->size() >= destination_hash.size() && it->left(destination_hash.size()) == destination_hash) {
					it = tags->erase(it);
				} else {
					++it;
				}
			}
		}
	}
	if (count > 0) {
		TRACEF("Released %u waiting path requests", count);
	}
	return count;
}

/*static*/ uint16_t Transport::remove_tunnels(const std::vector<Bytes>& hashes) {
	uint16_t count = 0;
	for (const auto& tunnel_id : hashes) {
		_tunnels.erase(tunnel_id);
		++count;
	}
	if (count > 0) {
		TRACEF("Released %u tunnels", count);
	}
	return count;
}
