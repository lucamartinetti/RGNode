// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RTNode (https://github.com/jrl290/RTNode-HeltecV4), then for
// RGNode (https://github.com/lucamartinetti/RGNode); the changes are in
// RGNode's git history, which includes RTNode's.

#pragma once

#include "Packet.h"
#include "Bytes.h"
#include "Type.h"
#include "NetStamp.h"
#include "AnnounceRate.h"

#include <map>
#include <vector>
#include <deque>
#include <list>
#include <set>
#include <array>
#include <memory>
#include <functional>
#include <stdint.h>

//#define INTERFACES_SET
//#define INTERFACES_LIST
#define INTERFACES_MAP

//#define DESTINATIONS_SET
#define DESTINATIONS_MAP

namespace RNS {

	class Reticulum;
	class Identity;
	class Destination;
	class Interface;
	class Link;
	class Packet;
	class PacketReceipt;

	class AnnounceHandler {
	public:
		// The initialisation method takes the optional
		// aspect_filter argument. If aspect_filter is set to
		// None, all announces will be passed to the instance.
		// If only some announces are wanted, it can be set to
		// an aspect string.
		AnnounceHandler(const char* aspect_filter = nullptr) { if (aspect_filter != nullptr) _aspect_filter = aspect_filter; }
		// This method will be called by Reticulums Transport
		// system when an announce arrives that matches the
		// configured aspect filter. Filters must be specific,
		// and cannot use wildcards.
		virtual void received_announce(const Bytes& destination_hash, const Identity& announced_identity, const Bytes& app_data) = 0;
		std::string& aspect_filter() { return _aspect_filter; }
	private:
		std::string _aspect_filter;
	};
	using HAnnounceHandler = std::shared_ptr<AnnounceHandler>;

    /*
    Through static methods of this class you can interact with the
    Transport system of Reticulum.
    */
	class Transport {

	public:
		class Callbacks {
		public:
			using receive_packet = void(*)(const Bytes& raw, const Interface& interface);
			using transmit_packet = void(*)(const Bytes& raw, const Interface& interface);
			using filter_packet = bool(*)(const Packet& packet);
			using radio_announce = void(*)(const Packet& packet, const RadioSignal& signal);
		public:
			receive_packet _receive_packet = nullptr;
			transmit_packet _transmit_packet = nullptr;
			filter_packet _filter_packet = nullptr;
			radio_announce _radio_announce = nullptr;
		friend class Transport;
		};

	public:

		class PacketEntry {
		public:
			PacketEntry() {}
			PacketEntry(const Bytes& raw, double sent_at, const Bytes& destination_hash) :
				_raw(raw),
				_sent_at(sent_at),
				_destination_hash(destination_hash)
			{
			}
			PacketEntry(const Packet& packet) :
				_raw(packet.raw()),
				_sent_at(packet.sent_at()),
				_destination_hash(packet.destination_hash()),
				_receiving_interface(packet.receiving_interface())
			{
			}
		public:
			Bytes _raw;
			double _sent_at = 0;
			Bytes _destination_hash;
			Interface _receiving_interface = {Type::NONE};
			bool _cached = false;
#ifndef NDEBUG
			inline std::string debugString() const {
				std::string dump;
				dump = "PacketEntry: destination_hash=" + _destination_hash.toHex() +
					" sent_at=" + std::to_string(_sent_at);
				return dump;
			}
#endif
		};

		// ── Multi-Path Path Table ───────────────────────────────────────
		// Each announce taken inserts a PathEntry: up to three coexist. At
		// forwarding time, select_path() picks the route of the newest
		// announce, and among routes of announces emitted in the same
		// second the best score = bitrate / (hops+1).
		// Replaces the old single-entry DestinationEntry path table.
		class PathEntry {
		public:
			PathEntry() {}
			PathEntry(double timestamp, const Bytes& next_hop, uint8_t hops, double expires, const Bytes& receiving_interface, const Bytes& packet_hash, uint64_t emitted = 0) :
				timestamp(timestamp),
				next_hop(next_hop),
				hops(hops),
				expires(expires),
				receiving_interface(receiving_interface),
				packet_hash(packet_hash),
				emitted(emitted)
			{
			}
			/// Score = bitrate / (hops+1).  Higher is better.
			/// Falls back to 1000 bps when interface bitrate is unknown.
			double score(uint32_t iface_bitrate) const {
				if (iface_bitrate == 0) iface_bitrate = 1000;
				return (double)iface_bitrate / (double)(hops + 1);
			}
			inline bool is_expired(double now) const { return now >= expires; }

		public:
			double timestamp = 0;
			Bytes next_hop;
			uint8_t hops = 0;
			double expires = 0;
			Bytes receiving_interface;   // interface hash
			Bytes packet_hash;           // for per-dest dedup
			// When the destination emitted the announce (announce_emitted()):
			// the route of the newest is the one used. Not saved with the
			// table: read_path_table() takes it from the cached announce.
			uint64_t emitted = 0;
#ifndef NDEBUG
			inline std::string debugString() const {
				std::string dump;
				dump = "PathEntry: ts=" + std::to_string(timestamp) +
					" nh=" + next_hop.toHex().substr(0,8) +
					" hops=" + std::to_string(hops) +
					" exp=" + std::to_string(expires) +
					" iface=" + receiving_interface.toHex().substr(0,8) +
					" pkt=" + packet_hash.toHex().substr(0,8);
				return dump;
			}
#endif
		};

		/// Max alternative paths stored per destination (N=3).
		static const size_t MAX_PATHS_PER_DEST = 3;

		// The announces heard for a destination while it has a path, as
		// Reticulum keeps them with its path entry: their random blobs (16
		// here; Reticulum keeps 64) and the newest emission time, of all
		// and of those taken as broadcasts (not path responses).
		static const uint8_t ANNOUNCE_HISTORY_BLOBS = 16;
		struct AnnounceHistory {
			uint64_t newest_emitted = 0;
			uint64_t newest_broadcast = 0;
			uint8_t  blobs[ANNOUNCE_HISTORY_BLOBS][10];
			uint8_t  count = 0;
			uint8_t  next = 0;
			bool has(const Bytes& blob) const;
			void add(const Bytes& blob, uint64_t emitted, bool broadcast);
		};
		static bool announce_is_fresh(const Bytes& destination_hash, const Bytes& random_blob, uint64_t emitted, uint8_t hops, bool broadcast);
		static bool first_broadcast(const Bytes& destination_hash, const Bytes& random_blob, uint64_t emitted, uint8_t hops);
		/// Max entries in the global anti-replay blob set.
		static const size_t MAX_GLOBAL_BLOBS = 16;

		// ── Legacy DestinationEntry (kept for tunnel path serialization) ──
		// CBA TODO Analyze safety of using Interface references here
		// CBA TODO Analyze safety of using Packet references here
		class DestinationEntry {
		public:
			DestinationEntry() {}
			DestinationEntry(double timestamp, const Bytes& received_from, uint8_t announce_hops, double expires, const std::set<Bytes>& random_blobs, const Bytes& receiving_interface, const Bytes& packet) :
				_timestamp(timestamp),
				_received_from(received_from),
				_hops(announce_hops),
				_expires(expires),
				_random_blobs(random_blobs),
				_receiving_interface(receiving_interface),
				_announce_packet(packet)
			{
			}
		public:
			inline Interface receiving_interface() const { return find_interface_from_hash(_receiving_interface); }
			inline Packet announce_packet() const { return get_cached_packet(_announce_packet); }
		public:
			double _timestamp = 0;
			Bytes _received_from;
			uint8_t _hops = 0;
			double _expires = 0;
			std::set<Bytes> _random_blobs;
			//Interface _receiving_interface = {Type::NONE};
			Bytes _receiving_interface;
			//const Packet& _announce_packet;
			//Packet _announce_packet = {Type::NONE};
			Bytes _announce_packet;
			inline bool operator < (const DestinationEntry& entry) const {
				// sort by ascending timestamp (oldest entries at the top)
				return _timestamp < entry._timestamp;
			}
#ifndef NDEBUG
			inline std::string debugString() const {
				std::string dump;
				dump = "DestinationEntry: timestamp=" + std::to_string(_timestamp) +
					" received_from=" + _received_from.toHex() +
					" hops=" + std::to_string(_hops) +
					" expires=" + std::to_string(_expires) +
					//" random_blobs=" + _random_blobs +
					" receiving_interface=" + _receiving_interface.toHex() +
					" announce_packet=" + _announce_packet.toHex();
				dump += " random_blobs=(";
				for (auto& blob : _random_blobs) {
					dump += blob.toHex() + ",";
				}
				dump += ")";
				return dump;
			}
#endif
		};

		// CBA TODO Analyze safety of using Inrerface references here
		// CBA TODO Analyze safety of using Packet references here
		class AnnounceEntry {
		public:
			AnnounceEntry(double timestamp, double retransmit_timeout, uint8_t retries, const Bytes& received_from, uint8_t hops, const Packet& packet, uint8_t local_rebroadcasts, bool block_rebroadcasts, const Interface& attached_interface) :
				_timestamp(timestamp),
				_retransmit_timeout(retransmit_timeout),
				_retries(retries),
				_received_from(received_from),
				_hops(hops),
				_packet(packet),
				_local_rebroadcasts(local_rebroadcasts),
				_block_rebroadcasts(block_rebroadcasts),
				_attached_interface(attached_interface)
			{
			}
		public:
			double _timestamp = 0;
			double _retransmit_timeout = 0;
			uint8_t _retries = 0;
			const Bytes _received_from;
			uint8_t _hops = 0;
			// CBA Storing packet reference causes memory issues, presumably because orignal packet is being destroyed
			//  MUST use instance instad of reference!!!
			//const Packet& _packet;
			const Packet _packet = {Type::NONE};
			uint8_t _local_rebroadcasts = 0;
			bool _block_rebroadcasts = false;
			const Interface _attached_interface = {Type::NONE};
		};

		// CBA TODO Analyze safety of using Inrerface references here
		class LinkEntry {
		public:
			LinkEntry(double timestamp, const Bytes& next_hop, const Interface& outbound_interface, uint8_t remaining_hops, const Interface& receiving_interface, uint8_t hops, const Bytes& destination_hash, bool validated, double proof_timeout) :
				_timestamp(timestamp),
				_next_hop(next_hop),
				_outbound_interface(outbound_interface),
				_remaining_hops(remaining_hops),
				_receiving_interface(receiving_interface),
				_hops(hops),
				_destination_hash(destination_hash),
				_validated(validated),
				_proof_timeout(proof_timeout)
			{
			}
		public:
			double _timestamp = 0;
			const Bytes _next_hop;
			const Interface _outbound_interface = {Type::NONE};
			uint8_t _remaining_hops = 0;
			Interface _receiving_interface = {Type::NONE};
			uint8_t _hops = 0;
			const Bytes _destination_hash;
			bool _validated = false;
			double _proof_timeout = 0;
		};

		// CBA TODO Analyze safety of using Inrerface references here
		class ReverseEntry {
		public:
			ReverseEntry(const Interface& receiving_interface, const Interface& outbound_interface, double timestamp) :
				_receiving_interface(receiving_interface),
				_outbound_interface(outbound_interface),
				_timestamp(timestamp)
			{
			}
		public:
			Interface _receiving_interface = {Type::NONE};
			Interface _outbound_interface = {Type::NONE};
			double _timestamp = 0;
			// Hops the packet had come when the node passed it on: how far
			// its sender, whom the proof goes back to, is. 0: not known.
			uint8_t _origin_hops = 0;
		};

		// CBA TODO Analyze safety of using Inrerface references here
		// A path request forwarded on behalf of others (RETICULUM_BEHAVIOUR.md
		// §2): who is waiting for the answer, and until when.
		class PathRequestEntry {
		public:
			PathRequestEntry(const Bytes& destination_hash, double timeout, const Interface& requesting_interface) :
				_destination_hash(destination_hash),
				_timeout(timeout),
				_requesting_interfaces{requesting_interface}
			{
			}
		public:
			Bytes _destination_hash;
			double _timeout = 0;
			std::vector<Interface> _requesting_interfaces;
		};

/*
		// CBA TODO Analyze safety of using Inrerface references here
		class SerialisedEntry {
		public:
			SerialisedEntry(const Bytes& destination_hash, double timestamp, const Bytes& received_from, uint8_t announce_hops, double expires, const std::set<Bytes>& random_blobs, Interface& receiving_interface, const Packet& packet) :
				_destination_hash(destination_hash),
				_timestamp(timestamp),
				_hops(announce_hops),
				_expires(expires),
				_random_blobs(random_blobs),
				_receiving_interface(receiving_interface),
				_announce_packet(packet)
			{
			}
		public:
			const Bytes _destination_hash;
			double _timestamp = 0;
			const Bytes _received_from;
			uint8_t _hops = 0;
			double _expires = 0;
			std::set<Bytes> _random_blobs;
			Interface _receiving_interface = {Type::NONE};
			Packet _announce_packet = {Type::NONE};
		};
*/

		// CBA TODO Analyze safety of using Inrerface references here
		class TunnelEntry {
		public:
			TunnelEntry(const Bytes& tunnel_id, const Bytes& interface_hash, double expires) :
				_tunnel_id(tunnel_id),
				_interface_hash(interface_hash),
				_expires(expires)
			{
			}
		public:
			const Bytes _tunnel_id;
			const Bytes _interface_hash;
			std::map<Bytes, DestinationEntry> _serialised_paths;
			double _expires = 0;
		};

		// Per-destination announce rate limiting (RETICULUM_BEHAVIOUR.md §13).
		using RateTable = AnnounceRate<Bytes>;

	public:
		static void start(const Reticulum& reticulum_instance);
		static void loop();
		static void jobs();
		static void transmit(Interface& interface, const Bytes& raw);
		// far: a frame sent for others between two ends more than one hop
		// away (RETICULUM_BEHAVIOUR.md §11), which an interface's
		// send_outgoing() can hold back; it asks sending_far().
		static void transmit(Interface& interface, const Bytes& raw, bool far);
		inline static bool sending_far() { return _sending_far; }
		static bool outbound(Packet& packet);
		static bool packet_filter(const Packet& packet);
		//static void inbound(const Bytes& raw, const Interface& interface = {Type::NONE});
		static void inbound(const Bytes& raw, const Interface& interface);
		static void inbound(const Bytes& raw);
		// Tunnel synthesis (RETICULUM_BEHAVIOUR.md §14).
		static void synthesize_tunnel(const Interface& interface);
		static Bytes tunnel_synthesis_data(const Interface& interface);
		// The implementation name and version this node gives in it.
		inline static void implementation(const std::string& name, const std::string& version) { _implementation_name = name; _implementation_version = version; }
		inline static const std::string& implementation_name() { return _implementation_name; }
		inline static const std::string& implementation_version() { return _implementation_version; }
		inline static uint32_t tunnel_synthesis_rejected() { return _tunnel_synthesis_rejected; }
		static void tunnel_synthesize_handler(const Bytes& data, const Packet& packet);
		static void handle_tunnel(const Bytes& tunnel_id, const Interface& interface);
		static void register_interface(Interface& interface);
		static void deregister_interface(const Interface& interface);
		// A peer left an interface that the next peer will reuse (a Bluetooth
		// slot): forget the paths, links and reverse entries through it
		// (RETICULUM_BEHAVIOUR.md §4). Returns how many.
		static size_t forget_interface_routes(const Interface& interface);
		// Path requests we forward for others (RETICULUM_BEHAVIOUR.md §2):
		// remember who asked, and answer them when the announce arrives.
		static void remember_asker(const Bytes& destination_hash, const Interface& asker);
		static void answer_forwarded_path_requests(const Packet& announce);
		static void register_local_client_interface(Interface& interface);
		inline static const std::map<Bytes, Interface&> get_interfaces() { return _interfaces; }
		static void register_destination(Destination& destination);
		static void deregister_destination(const Destination& destination);
		static void register_link(Link& link);
		static void activate_link(Link& link);
		static void register_announce_handler(HAnnounceHandler handler);
		static void deregister_announce_handler(HAnnounceHandler handler);
		static Interface find_interface_from_hash(const Bytes& interface_hash);
		static bool should_cache_packet(const Packet& packet);
		static bool cache_packet(const Packet& packet, bool force_cache = false);
		static Packet get_cached_packet(const Bytes& packet_hash);
		static bool clear_cached_packet(const Bytes& packet_hash);
		static bool cache_request_packet(const Packet& packet);
		static void cache_request(const Bytes& packet_hash, const Destination& destination);
		static bool remove_path(const Bytes& destination_hash);
		static bool has_path(const Bytes& destination_hash);
		static uint8_t hops_to(const Bytes& destination_hash);
		static Bytes next_hop(const Bytes& destination_hash);
		static Interface next_hop_interface(const Bytes& destination_hash);
		static uint32_t next_hop_interface_bitrate(const Bytes& destination_hash);
		static uint16_t next_hop_interface_hw_mtu(const Bytes& destination_hash);
		static double next_hop_per_bit_latency(const Bytes& destination_hash);
		static double next_hop_per_byte_latency(const Bytes& destination_hash);
		static double first_hop_timeout(const Bytes& destination_hash);
		static double extra_link_proof_timeout(const Interface& interface);
		static bool expire_path(const Bytes& destination_hash);
		// A packet that only `destination_hash` can have sent has arrived on
		// `interface`. Its paths through that interface count as fresh from
		// now: outbound() then sends a packet back on the best of them,
		// once, without asking for the path again. False without such a path.
		static bool heard_from(const Bytes& destination_hash, const Interface& interface);
		// The announce the path the node uses to a destination came from
		// (its packet's hash), that of the newest announce (select_path());
		// empty with no path.
		static Bytes newest_path_announce(const Bytes& destination_hash);
		// Drops every path to a destination but the one the node uses, that
		// of the newest announce (select_path()), which is the one path
		// Reticulum itself would have: there a newer announce replaces the
		// path, also when it came over more hops. True when a path went.
		static bool keep_newest_path(const Bytes& destination_hash);
		// A packet the node sent along its route to a destination went
		// unacknowledged, and the node is about to ask for the path. For
		// `seconds` a path response for the destination from another
		// neighbour than that route's is taken as a route though its
		// announce was heard before; the first one taken ends the doubt,
		// and the route in doubt is put aside (end_trial()). Its announce is
		// often no newer than that route's, which would otherwise still be
		// the one used.
		// The replay check would refuse it, and the node would keep the
		// route that failed until a newer announce reached it. The route's
		// own neighbour answers too, from what it holds, and usually first:
		// that says nothing new and is left to the replay check. A path
		// response is not passed on, so nothing spreads. Reticulum does the
		// like where it has reason to doubt a path: Transport takes a heard
		// announce for a path marked unresponsive, and LXMF drops the path
		// to a message that stays unproved, then takes whatever answers its
		// path request.
		static void doubt_path(const Bytes& destination_hash, double seconds);
		static bool path_doubted(const Bytes& destination_hash);
		// Whether a path response for the destination that came from
		// `next_hop` over the interface is such an answer.
		static bool answers_doubt(const Bytes& destination_hash, const Bytes& next_hop, const Bytes& interface_hash);
		// A route taken in doubt is on trial: the routes it replaced are
		// kept aside, out of the table, until the node knows whether the
		// first packet it sent along it was acknowledged. path_on_trial():
		// whether the route in use is one on trial. end_trial(): with the
		// packet acknowledged the routes kept aside go; without, the route
		// on trial goes and they come back, those not expired. True when
		// the table changed. Any other route taken for the destination, as
		// from a newer announce, ends the trial: what was kept aside goes.
		// A route that worked is so not lost to a neighbour's answer that
		// leads nowhere: the neighbour may hold a route that is out of
		// date, and on a way that loses many packets its answer arrives
		// where the failed route's own neighbour's is lost.
		static bool path_on_trial(const Bytes& destination_hash);
		static bool end_trial(const Bytes& destination_hash, bool acknowledged);
		static bool mark_path_unresponsive(const Bytes& destination_hash, const Bytes& blocked_interface = {});
		//static void request_path(const Bytes& destination_hash, const Interface& on_interface = {Type::NONE}, const Bytes& tag = {}, bool recursive = false);
		// far: a request passed on for someone beyond another transport node
		// (RETICULUM_BEHAVIOUR.md §11).
		static void request_path(const Bytes& destination_hash, const Interface& on_interface, const Bytes& tag = {}, bool recursive = false, const Bytes& ext = {}, bool far = false);
		static void request_path(const Bytes& destination_hash);
		static void path_request_handler(const Bytes& data, const Packet& packet);
		static void path_request(const Bytes& destination_hash, bool is_from_local_client, const Interface& attached_interface, const Bytes& requestor_transport_id = {}, const Bytes& tag = {}, const Bytes& ext = {});
		// Network stamps on path requests (RETICULUM_BEHAVIOUR.md §8): the
		// stamps this node makes, a slice of work per loop() pass.
		static void forward_path_request(const Bytes& destination_hash, const Interface& attached_interface, const Bytes& tag, bool recursive, const Bytes& ext, bool far = false);
		static bool queue_path_request_stamp(const Bytes& destination_hash, const Bytes& tag, const Interface& interface, bool forward, bool recursive, bool far = false);
		static void work_on_stamps();
		inline static bool stamp_path_requests() { return _stamp_path_requests; }
		inline static void stamp_path_requests(bool stamp) { _stamp_path_requests = stamp; }
		inline static NetStamp::Cost path_request_stamp_value() { return _path_request_stamp_value; }
		inline static void path_request_stamp_value(NetStamp::Cost value) { _path_request_stamp_value = value; }
		// Network stamps on this node's own announces (RETICULUM_BEHAVIOUR.md
		// §8). announce_stamp() writes the extension for a destination that
		// has its stamp; for one that has not, it sees that one gets made,
		// and sets *coming when it will be.
		static bool announce_stamp(const Destination& destination, const Bytes& app_data, bool path_response, uint8_t* ext, bool* coming = nullptr);
		// An announce of this node's own, put off by its destination for a
		// few seconds (RETICULUM_BEHAVIOUR.md §8, "One announce a second"):
		// jobs() makes it when it is due.
		static void defer_announce(const Destination& destination, const Bytes& app_data, const Interface& attached_interface, const Bytes& tag, double due);
		// Where stamps are kept across restarts: load() fills in
		// NetStamp::STAMP_LENGTH bytes and returns true when it has a stamp
		// for the destination; save() keeps one.
		typedef bool (*load_stamp)(const Bytes& destination_hash, uint8_t* stamp);
		typedef void (*save_stamp)(const Bytes& destination_hash, const uint8_t* stamp);
		inline static void set_stamp_store(load_stamp load, save_stamp save) { _load_stamp = load; _save_stamp = save; }
		inline static bool stamp_announces() { return _stamp_announces; }
		inline static void stamp_announces(bool stamp) { _stamp_announces = stamp; }
		inline static NetStamp::Cost announce_stamp_value() { return _announce_stamp_value; }
		inline static void announce_stamp_value(NetStamp::Cost value) { _announce_stamp_value = value; }
		// The node's own announce stamps made so far (diagnostics, tests).
		static uint8_t announce_stamps_ready();
		// Requiring stamps of others (RETICULUM_BEHAVIOUR.md §8); on, as on
		// Reticulum 1.6.2, unless a build turns it off. The node then also
		// sends nothing of its own without a stamp. The costs are what a path
		// request and an announce must meet.
		inline static bool require_stamps() { return _require_stamps; }
		inline static void require_stamps(bool require) { _require_stamps = require; }
		inline static NetStamp::Cost path_request_cost() { return _path_request_cost; }
		inline static void path_request_cost(NetStamp::Cost cost) { _path_request_cost = cost; }
		inline static NetStamp::Cost announce_cost() { return _announce_cost; }
		inline static void announce_cost(NetStamp::Cost cost) { _announce_cost = cost; }
		static bool detach_interfaces();
		static void drop_announce_queues();
		static bool announce_cap_allows(const Interface& interface, const Packet& announce, double now);
		static bool path_response_cap_allows(const Interface& interface, double now);
		static void path_response_cap_used(const Interface& interface, size_t bytes, double now);
		static void process_announce_queues();
		static uint64_t announce_emitted(const Packet& packet);
		static void write_packet_hashlist();
		static bool read_path_table();
		static bool write_path_table();
		static void read_tunnel_table();
		static void write_tunnel_table();
		static void persist_data();
		static void clean_caches();
		static void clean_cache_files();   // flash side of the announce cache
		static void release_held_announces();
		static size_t ingress_held_count();
		static uint32_t ingress_dropped_count();
		static void clear_caches_in_memory();   // heap pressure: half the reverse table, unproven link requests, kept path answers (keeps the duplicate filter)
		static void dump_stats();
		// The path table by distance and age, every 10 minutes, and every
		// route in it every 30 (called from dump_stats()).
		static void dump_paths(double now);
		static void dump_whitelists();
		static void exit_handler();

		static uint16_t remove_reverse_entries(const std::vector<Bytes>& hashes);
		static void remember_reverse(const Bytes& truncated_hash, const ReverseEntry& entry);
		static bool remember_link(const Bytes& link_id, const LinkEntry& entry);
		static uint16_t remove_links(const std::vector<Bytes>& hashes);
		static uint16_t remove_paths(const std::vector<Bytes>& hashes);
		static uint16_t remove_discovery_path_requests(const std::vector<Bytes>& hashes);
		static uint16_t remove_tunnels(const std::vector<Bytes>& hashes);

		static Destination find_destination_from_hash(const Bytes& destination_hash);
		static bool is_whitelisted_packet_address(const Bytes& destination_hash);
		// FIREWALL_MODE: an address this node itself has to do with, kept
		// among the addresses the LAN side mentioned (FIREWALL_ADDRESSES.md,
		// "Addresses the node mentions itself"). To be called again every so
		// often: the list is culled like any other.
		static void firewall_mention(const Bytes& address);
		static uint32_t firewall_blocked_count();
		static bool packet_contains_whitelisted_address(const Packet& packet);
		static const char* packet_whitelist_annotation(const Packet& packet);

		// CBA
		static void cull_path_table();

		/// The route the node uses to a destination (RETICULUM_BEHAVIOUR.md
		/// §16): of the live routes, that of the newest announce, as
		/// Reticulum keeps the path of the newest announce it took; among
		/// routes of announces emitted in the same second, the best score =
		/// bitrate/(hops+1). Returns nullptr if no valid path exists.
		static const PathEntry* select_path(const Bytes& destination_hash);

		/// The path for what came in on `arrived_on`: a packet to pass on, or
		/// a path request to answer. What came in on the backbone gets the
		/// path that is not on the backbone select_path() would choose among
		/// those, if there is one; all else, and a destination heard on the
		/// backbone alone, gets select_path().
		static const PathEntry* select_path_for(const Bytes& destination_hash, const Interface& arrived_on);

		/// Return all non-expired path entries for a destination, in the
		/// order select_path() ranks them (the one it chooses first). Used
		/// by outbound hedging to walk paths in that order, stopping at the
		/// first fresh one.
		static std::vector<PathEntry> select_all_paths(const Bytes& destination_hash);

		// getters/setters
		static inline void set_receive_packet_callback(Callbacks::receive_packet callback) { _callbacks._receive_packet = callback; }
		static inline void set_transmit_packet_callback(Callbacks::transmit_packet callback) { _callbacks._transmit_packet = callback; }
		static inline void set_filter_packet_callback(Callbacks::filter_packet callback) { _callbacks._filter_packet = callback; }
		// Given each copy of an announce that a radio received and this node
		// takes: past the filters and the distance limit, its signature good,
		// its hops counted (1: straight from its sender). One that ingress
		// control held comes when it is let in, with the signal and the time
		// it arrived with. It only looks on.
		static inline void set_radio_announce_callback(Callbacks::radio_announce callback) { _callbacks._radio_announce = callback; }
		static inline const Reticulum& reticulum() { return _owner; }
		static inline const Identity& identity() { return _identity; }
		inline static uint16_t path_table_maxsize() { return _path_table_maxsize; }
		inline static void path_table_maxsize(uint16_t path_table_maxsize) { _path_table_maxsize = path_table_maxsize; }
		inline static uint16_t probe_destination_enabled() { return _path_table_maxpersist; }
		inline static void path_table_maxpersist(uint16_t path_table_maxpersist) { _path_table_maxpersist = path_table_maxpersist; }
		// An announce from farther than this, heard on an interface other
		// than a backbone, is not taken unless its destination has a route
		// or a path request waits for it (RETICULUM_BEHAVIOUR.md §10).
		// PATHFINDER_M, the default, is no limit.
		inline static uint8_t path_table_max_hops() { return _path_table_max_hops; }
		inline static void path_table_max_hops(uint8_t hops) { _path_table_max_hops = hops; }
		inline static uint32_t far_announces_refused() { return _far_announces_refused; }
		// Announce type filter (RETICULUM_BEHAVIOUR.md §15). A type is a
		// full name ("lxmf.delivery") or its name hash in hex between angle
		// brackets ("<6ec60bc318e2c0f0d908>"). They return false for neither.
		static bool ignore_destination_type(const std::string& type);
		static bool allow_destination_type(const std::string& type);
		// Only allowed types, and those of the node's own devices. Turning
		// it on allows lxmf.delivery, which the node's telemetry and
		// updates need.
		static void required_types_only(bool only);
		inline static bool required_types_only() { return _required_types_only; }
		static void clear_destination_types();
		// Announces the filter dropped.
		inline static uint32_t announces_type_filtered() { return _announces_type_filtered; }
		// What transport did since the node started, for its telemetry
		// (TELEMETRY.md has each). Only counted: nothing here changes what
		// the node does.
		struct Activity {
			uint32_t announces_received = 0;        // that came in, copies too (not those let in again after being held)
			uint32_t announces_rebroadcast = 0;     // of other nodes, sent on: each try; not path responses
			uint32_t announces_kept_off = 0;        // not broadcast on an interface for its announce settings (LoRa's)
			uint32_t announces_stamp_rejected = 0;  // dropped for their stamp (stamps required)
			uint32_t path_requests_received = 0;    // taken in: well formed, stamped if need be, not a copy of one taken
			uint32_t path_requests_answered = 0;    // of those, answered: for a destination of the node's, or from the path table
			uint32_t path_requests_forwarded = 0;   // of those, for an unknown path: passed on, or waiting on one passed on
			uint32_t paths_learned = 0;             // routes taken to a destination with no live route before
			uint32_t next_hop_changes = 0;          // announces taken that changed the neighbour or interface of a known destination's route
			uint32_t packets_relayed = 0;           // passed on as a transport node
			uint32_t duplicates_dropped = 0;        // dropped by the duplicate filter
		};
		inline static const Activity& activity() { return _activity; }
		// CBA TEST
		static inline void identity(Identity& identity) { _identity = identity; }

		inline static const std::map<Bytes, std::deque<PathEntry>>& get_destination_table() { return _destination_table; }
		inline static const RateTable& get_announce_rate_table() { return _announce_rate_table; }
		// Announces the rate limit kept the node from passing on.
		inline static uint32_t announces_rate_blocked() { return _announces_rate_blocked; }
		// Announces waiting to be rebroadcast, and ones held back for a path response.
		inline static size_t announce_table_size() { return _announce_table.size(); }
		inline static size_t held_announces_size() { return _held_announces.size(); }
		// Packets passed on whose proofs may come back this way.
		inline static size_t reverse_table_size() { return _reverse_table.size(); }
		// Packets sent whose proofs are still awaited.
		inline static size_t receipts_size() { return _receipts.size(); }
		inline static const std::map<Bytes, LinkEntry>& get_link_table() { return _link_table; }
		inline static const std::set<Link>& get_active_links() { return _active_links; }
		inline static const std::set<Link>& get_pending_links() { return _pending_links; }

	private:
		// CBA MUST use references to interfaces here in order for virtul overrides for send/receive to work
#if defined(INTERFACES_SET)
		// set sorted, can use find
		//static std::set<std::reference_wrapper<const Interface>, std::less<const Interface>> _interfaces;           // All active interfaces
		static std::set<std::reference_wrapper<Interface>, std::less<Interface>> _interfaces;           // All active interfaces
#elif defined(INTERFACES_LIST)
		// list is unsorted, can't use find
		static std::list<std::reference_wrapper<Interface>> _interfaces;           // All active interfaces
#elif defined(INTERFACES_MAP)
		// map is sorted, can use find
		static std::map<Bytes, Interface&> _interfaces;           // All active interfaces
#endif
#if defined(DESTINATIONS_SET)
		static std::set<Destination> _destinations;           // All active destinations
#elif defined(DESTINATIONS_MAP)
		static std::map<Bytes, Destination> _destinations;           // All active destinations
#endif
		// CBA TODO: Reconsider using std::set for enforcing uniqueness. Maybe consider std::map keyed on hash instead
		static std::set<Link> _pending_links;           // Links that are being established
		static std::set<Link> _active_links;           // Links that are active
		static std::vector<Bytes> _packet_hashlist;           // Flat vector for duplicate detection (linear search, no fragmentation)
		static std::list<PacketReceipt> _receipts;           // Receipts of all outgoing packets for proof processing

		// TODO: "destination_table" should really be renamed to "path_table"
		// Notes on memory usage: 1 megabyte of memory can store approximately
		// 55.100 path table entries or approximately 22.300 link table entries.

		static std::map<Bytes, AnnounceEntry> _announce_table;           // A table for storing announces currently waiting to be retransmitted
		// Multi-path path table: dest_hash → deque of PathEntry (newest-first, max N=3)
		static std::map<Bytes, std::deque<PathEntry>> _destination_table;
		// Announces behind current paths, kept in RAM (PSRAM on the V4) so a
		// path request can be answered without a flash write per announce.
		// write_path_table() puts the ones behind persisted paths on flash, and
		// get_cached_packet() falls back to flash for paths restored at boot.
		// Flat vector: bounded by the path table, linear search is fine.
		struct CachedAnnounce {
			Bytes packet_hash;
			Bytes raw;
			double sent_at = 0;
			bool on_flash = false;
		};
		static std::vector<CachedAnnounce> _announce_cache;
		static void prune_announce_cache();
		static void persist_cached_announce(const Bytes& packet_hash);
		// Global anti-replay blob vector (capped at MAX_GLOBAL_BLOBS, linear search OK at N=8)
		static std::vector<Bytes> _global_blobs;
		static std::vector<std::pair<Bytes, ReverseEntry>> _reverse_table;           // Flat vector for proof/reply routing (no tree nodes)
		static std::map<Bytes, LinkEntry> _link_table;           // A lookup table containing hops for links
		static std::map<Bytes, AnnounceHistory> _announce_history; // per destination with a path (announce_is_fresh)
		static std::map<Bytes, AnnounceEntry> _held_announces;           // A table containing temporarily held announce-table entries
		static std::set<HAnnounceHandler> _announce_handlers;           // A table storing externally registered announce handlers
		static std::map<Bytes, TunnelEntry> _tunnels;           // A table storing tunnels to other transport instances
		static RateTable _announce_rate_table;           // Announce rate limiting, bounded like the path table
		static uint32_t _announces_rate_blocked;
		static double _announce_rate_culled;
		static std::vector<std::pair<Bytes, double>> _path_requests;           // Flat vector for path request timestamps (no tree nodes)
		// Destinations whose route is in doubt (doubt_path()): the route,
		// and until when.
		struct DoubtedPath {
			Bytes next_hop;
			Bytes interface_hash;
			double until = 0;
		};
		static const uint8_t MAX_DOUBTED_PATHS = 8;
		static std::vector<std::pair<Bytes, DoubtedPath>> _doubted_paths;
		// Routes taken in doubt and on trial (end_trial()): which route,
		// and the routes it replaced. As many as there are doubts.
		struct TriedPath {
			Bytes packet_hash;
			Bytes next_hop;
			Bytes interface_hash;
			std::vector<PathEntry> replaced;
		};
		static std::vector<std::pair<Bytes, TriedPath>> _tried_paths;

		static std::vector<std::pair<Bytes, PathRequestEntry>> _discovery_path_requests;       // Flat vector for waiting path requests (no tree nodes)
		static std::set<Bytes> _discovery_pr_tags;       // A table for keeping track of tagged path requests
		static std::set<Bytes> _discovery_pr_tags_prev;  // and the generation before it (as Reticulum keeps them)

		// Transport control destinations are used
		// for control purposes like path requests
		static std::set<Destination> _control_destinations;
		static std::set<Bytes> _control_hashes;

		// Interfaces for communicating with
		// local clients connected to a shared
		// Reticulum instance


		static std::map<Bytes, Bytes> _pending_local_path_requests;

		// A path request waiting for its stamp (RETICULUM_BEHAVIOUR.md §8).
		// The first in the queue is the one being worked on.
		struct PathRequestStampJob {
			Bytes destination_hash;
			Bytes tag;
			// forward: the interface the request came in on. Otherwise the
			// one to send it on, or none for all of them.
			Interface interface = {Type::NONE};
			bool forward = false;    // a request passed on for someone else
			bool recursive = false;
			bool far = false;        // passed on for someone beyond another transport
			double queued = 0;
		};
		static const uint8_t PATH_REQUEST_STAMP_JOBS = 8;
		static PathRequestStampJob _path_request_stamp_jobs[PATH_REQUEST_STAMP_JOBS];
		static uint8_t _path_request_stamp_job_count;
		static NetStamp::Search _path_request_stamp_search;
		static bool _stamp_path_requests;
		static NetStamp::Cost _path_request_stamp_value;

		// The stamp of a destination this node announces (RETICULUM_BEHAVIOUR.md §8).
		struct AnnounceStamp {
			enum State : uint8_t { WANTED, READY, NONE_TO_MAKE };
			Bytes destination_hash;
			uint8_t stamp[NetStamp::STAMP_LENGTH];
			State state = WANTED;
			bool announce_again = false;  // announced without a stamp meanwhile
			Bytes app_data;               // the app data of that announce
		};
		static const uint8_t ANNOUNCE_STAMPS = 4;
		static AnnounceStamp _announce_stamps[ANNOUNCE_STAMPS];
		static uint8_t _announce_stamp_count;
		static NetStamp::Search _announce_stamp_search;
		static int8_t _announce_stamp_searching;  // which one the search is for; -1: none
		static double _announce_stamp_search_started;
		static bool _stamp_announces;
		static NetStamp::Cost _announce_stamp_value;
		static load_stamp _load_stamp;
		static save_stamp _save_stamp;
		static bool _require_stamps;
		static NetStamp::Cost _path_request_cost;
		static NetStamp::Cost _announce_cost;
		static uint32_t _unstamped_dropped;
		static bool work_on_path_request_stamp();
		static bool work_on_announce_stamp();
		static bool announce_stamp_material(const Bytes& destination_hash, uint8_t* material);
		struct DeferredAnnounce {
			Destination destination;
			Bytes app_data;
			Interface attached_interface;
			Bytes tag;
			double due;
		};
		static std::vector<DeferredAnnounce> _deferred_announces;
		static void make_deferred_announces();

		// CBA
		static std::map<Bytes, PacketEntry> _packet_table;           // A lookup table containing announce packets for known paths
		static std::set<Bytes> _known_cached_packet_hashes;          // Packet hashes confirmed cached in this boot



		static double _start_time;
		static bool _jobs_locked;
		// Holds _jobs_locked for one inbound()/outbound() call and clears it on
		// every way out. Every return has to clear it: the returns that did
		// not left jobs() — announce rebroadcasts, table culls — stopped until
		// some other packet went all the way through.
		struct JobsLock {
			JobsLock() { _jobs_locked = true; }
			~JobsLock() { _jobs_locked = false; }
		};
		static bool _jobs_running;
		static float _job_interval;
		static double _jobs_last_run;
		static double _links_last_checked;
		static float _links_check_interval;
		static double _receipts_last_checked;
		static float _receipts_check_interval;
		static double _announces_last_checked;
		static float _announces_check_interval;
		static double _tables_last_culled;
		static float _tables_cull_interval;
		static bool _saving_path_table;
		static uint16_t _hashlist_maxsize;
		static uint16_t _max_pr_tags;

		// CBA
		static uint16_t _path_table_maxsize;
		static uint16_t _path_table_maxpersist;
		static uint8_t _path_table_max_hops;
		static bool _sending_far;
		static bool _outbound_far;   // the packet outbound() sends is a far path request
		static uint32_t _far_announces_refused;
		static std::string _implementation_name;
		static std::string _implementation_version;
		static uint32_t _tunnel_synthesis_rejected;
		static Bytes _tunnel_synthesize_hash;
		static std::vector<Bytes> _ignored_types;
		static std::vector<Bytes> _allowed_types;
		static bool _required_types_only;
		static uint32_t _announces_type_filtered;
		static double _last_saved;
		static float _save_interval;
		static uint32_t _destination_table_crc;

		static Reticulum _owner;
		static Identity _identity;

		// CBA
		static Callbacks _callbacks;

		static Activity _activity;

		// CBA Stats
		static uint32_t _packets_sent;
		static uint32_t _packets_received;
		static uint32_t _destinations_added;
		// For dump_paths(): destinations pushed out of a full table since the
		// last summary, by distance, and their summed age.
		static uint32_t _paths_evicted[5];
		static double _paths_evicted_age;
		static uint32_t _paths_added;
		static uint32_t _paths_refused;
		static double _paths_last_summary;
		static double _paths_last_list;
		static size_t _last_memory;
		static size_t _last_flash;
	};

	template <typename M, typename S> 
	void MapToValues(const M& m, S& s) {
		for (typename M::const_iterator it = m.begin(); it != m.end(); ++it) {
			s.insert(it->second);
		}
	}

	template <typename M, typename S> 
	void MapToPairs(const M& m, S& s) {
		for (typename M::const_iterator it = m.begin(); it != m.end(); ++it) {
			s.push_back(*it);
		}
	}
}
