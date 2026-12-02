// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RTNode (https://github.com/jrl290/RTNode-HeltecV4), then for
// RGNode (https://github.com/lucamartinetti/RGNode); the changes are in
// RGNode's git history, which includes RTNode's.

#include "Identity.h"

#include "Reticulum.h"
#include "Transport.h"
#include "Packet.h"
#include "Log.h"
#include "Utilities/OS.h"
#include "Utilities/Crc.h"
#include "Cryptography/Ed25519.h"
#include "Cryptography/X25519.h"
#include "Cryptography/HKDF.h"
#include "Cryptography/Token.h"
#include "Cryptography/Random.h"

#include <algorithm>
#include <vector>
#include <string.h>

using namespace RNS;
using namespace RNS::Type::Identity;
using namespace RNS::Cryptography;
using namespace RNS::Utilities;

/*static*/ std::map<Bytes, Identity::IdentityEntry> Identity::_known_destinations;
/*static*/ bool Identity::_saving_known_destinations = false;
// CBA
// CBA ACCUMULATES
/*static*/ //uint16_t Identity::_known_destinations_maxsize = 100;
/*static*/ uint16_t Identity::_known_destinations_maxsize = 100;

Identity::Identity(bool create_keys /*= true*/) : _object(new Object()) {
	if (create_keys) {
		createKeys();
	}
	MEM("Identity object created, this: " + std::to_string((uintptr_t)this) + ", data: " + std::to_string((uintptr_t)_object.get()));
}

void Identity::createKeys() {
	assert(_object);

	// CRYPTO: create encryption private keys
	_object->_prv           = Cryptography::X25519PrivateKey::generate();
	_object->_prv_bytes     = _object->_prv->private_bytes();
	//TRACE("Identity::createKeys: prv bytes:     " + _object->_prv_bytes.toHex());

	// CRYPTO: create signature private keys
	_object->_sig_prv       = Cryptography::Ed25519PrivateKey::generate();
	_object->_sig_prv_bytes = _object->_sig_prv->private_bytes();
	//TRACE("Identity::createKeys: sig prv bytes: " + _object->_sig_prv_bytes.toHex());

	// CRYPTO: create encryption public keys
	_object->_pub           = _object->_prv->public_key();
	_object->_pub_bytes     = _object->_pub->public_bytes();
	//TRACE("Identity::createKeys: pub bytes:     " + _object->_pub_bytes.toHex());

	// CRYPTO: create signature public keys
	_object->_sig_pub       = _object->_sig_prv->public_key();
	_object->_sig_pub_bytes = _object->_sig_pub->public_bytes();
	//TRACE("Identity::createKeys: sig pub bytes: " + _object->_sig_pub_bytes.toHex());

	update_hashes();

	VERBOSE("Identity keys created for " + _object->_hash.toHex());
}

/*
Load a private key into the instance.

:param prv_bytes: The private key as *bytes*.
:returns: True if the key was loaded, otherwise False.
*/
bool Identity::load_private_key(const Bytes& prv_bytes) {
	assert(_object);

	try {

		_object->_prv_bytes     = prv_bytes.left(Type::Identity::KEYSIZE/8/2);
		_object->_prv           = X25519PrivateKey::from_private_bytes(_object->_prv_bytes);
		//TRACE("Identity::load_private_key: prv bytes:     " + _object->_prv_bytes.toHex());

		_object->_sig_prv_bytes = prv_bytes.mid(Type::Identity::KEYSIZE/8/2);
		_object->_sig_prv       = Ed25519PrivateKey::from_private_bytes(_object->_sig_prv_bytes);
		//TRACE("Identity::load_private_key: sig prv bytes: " + _object->_sig_prv_bytes.toHex());

		_object->_pub           = _object->_prv->public_key();
		_object->_pub_bytes     = _object->_pub->public_bytes();
		//TRACE("Identity::load_private_key: pub bytes:     " + _object->_pub_bytes.toHex());

		_object->_sig_pub       = _object->_sig_prv->public_key();
		_object->_sig_pub_bytes = _object->_sig_pub->public_bytes();
		//TRACE("Identity::load_private_key: sig pub bytes: " + _object->_sig_pub_bytes.toHex());

		update_hashes();

		return true;
	}
	catch (std::exception& e) {
		ERROR("Failed to load identity key");
		ERRORF("The contained exception was: %s", e.what());
		return false;
	}
}

/*
Load a public key into the instance.

:param pub_bytes: The public key as *bytes*.
:returns: True if the key was loaded, otherwise False.
*/
void Identity::load_public_key(const Bytes& pub_bytes) {
	assert(_object);

	try {

		//_pub_bytes     = pub_bytes[:Identity.KEYSIZE//8//2]
		_object->_pub_bytes     = pub_bytes.left(Type::Identity::KEYSIZE/8/2);
		//TRACE("Identity::load_public_key: pub bytes:     " + _object->_pub_bytes.toHex());

		//_sig_pub_bytes = pub_bytes[Identity.KEYSIZE//8//2:]
		_object->_sig_pub_bytes = pub_bytes.mid(Type::Identity::KEYSIZE/8/2);
		//TRACE("Identity::load_public_key: sig pub bytes: " + _object->_sig_pub_bytes.toHex());

		_object->_pub           = X25519PublicKey::from_public_bytes(_object->_pub_bytes);
		_object->_sig_pub       = Ed25519PublicKey::from_public_bytes(_object->_sig_pub_bytes);

		update_hashes();
	}
	catch (std::exception& e) {
		ERRORF("Error while loading public key, the contained exception was: %s", e.what());
	}
}

bool Identity::load(const char* path) {
	TRACE("Reading identity key from storage...");
#if defined(RNS_USE_FS)
	try {
		Bytes prv_bytes;
		if (OS::read_file(path, prv_bytes) > 0) {
			return load_private_key(prv_bytes);
		}
		else {
			return false;
		}
	}
	catch (std::exception& e) {
		ERROR("Error while loading identity from " + std::string(path));
		ERRORF("The contained exception was: %s", e.what());
	}
#endif
	return false;
}

/*
Saves the identity to a file. This will write the private key to disk,
and anyone with access to this file will be able to decrypt all
communication for the identity. Be very careful with this method.

:param path: The full path specifying where to save the identity.
:returns: True if the file was saved, otherwise False.
*/
bool Identity::to_file(const char* path) {
	TRACE("Writing identity key to storage...");
#if defined(RNS_USE_FS)
	try {
		return (OS::write_file(path, get_private_key()) == get_private_key().size());
	}
	catch (std::exception& e) {
		ERRORF("Error while saving identity to %s", path);
		ERRORF("The contained exception was: %s", e.what());
	}
#endif
	return false;
}


/*
Create a new :ref:`RNS.Identity<api-identity>` instance from a file.
Can be used to load previously created and saved identities into Reticulum.

:param path: The full path to the saved :ref:`RNS.Identity<api-identity>` data
:returns: A :ref:`RNS.Identity<api-identity>` instance, or *None* if the loaded data was invalid.
*/
/*static*/ const Identity Identity::from_file(const char* path) {
	Identity identity(false);
	if (identity.load(path)) {
		return identity;
	}
	return {Type::NONE};
}

/*static*/ void Identity::remember(const Bytes& packet_hash, const Bytes& destination_hash, const Bytes& public_key, const Bytes& app_data /*= {Bytes::NONE}*/) {
	if (public_key.size() != Type::Identity::KEYSIZE/8) {
		throw std::invalid_argument("Can't remember " + destination_hash.toHex() + ", the public key size of " + std::to_string(public_key.size()) + " is not valid.");
	}
	else {
		// A new announce replaces what was known, as in Python: insert()
		// kept the first one, so the time (which the cull goes by) and the
		// app data never changed after the first announce.
		const IdentityEntry entry(OS::time(), packet_hash, public_key, app_data);
		auto iter = _known_destinations.find(destination_hash);
		if (iter != _known_destinations.end()) { iter->second = entry; }
		else { _known_destinations.insert({destination_hash, entry}); }
	}
}

/*
Recall identity for a destination hash.

:param destination_hash: Destination hash as *bytes*.
:returns: An :ref:`RNS.Identity<api-identity>` instance that can be used to create an outgoing :ref:`RNS.Destination<api-destination>`, or *None* if the destination is unknown.
*/
/*static*/ Identity Identity::recall(const Bytes& destination_hash) {
	TRACE("Identity::recall...");
	auto iter = _known_destinations.find(destination_hash);
	if (iter != _known_destinations.end()) {
		TRACE("Identity::recall: Found identity entry for destination " + destination_hash.toHex());
		const IdentityEntry& identity_data = (*iter).second;
		Identity identity(false);
		identity.load_public_key(identity_data._public_key);
		identity.app_data(identity_data._app_data);
		return identity;
	}
	else {
		TRACE("Identity::recall: Unable to find identity entry for destination " + destination_hash.toHex() + ", performing destination lookup...");
		Destination registered_destination(Transport::find_destination_from_hash(destination_hash));
		if (registered_destination) {
			TRACE("Identity::recall: Found destination " + destination_hash.toHex());
			Identity identity(false);
			identity.load_public_key(registered_destination.identity().get_public_key());
			identity.app_data({Bytes::NONE});
			return identity;
		}
		TRACE("Identity::recall: Unable to find destination " + destination_hash.toHex());
		return {Type::NONE};
	}
}

/*
Recall last heard app_data for a destination hash.

:param destination_hash: Destination hash as *bytes*.
:returns: *Bytes* containing app_data, or *None* if the destination is unknown.
*/
/*static*/ Bytes Identity::recall_app_data(const Bytes& destination_hash) {
	TRACE("Identity::recall_app_data...");
	auto iter = _known_destinations.find(destination_hash);
	if (iter != _known_destinations.end()) {
		TRACE("Identity::recall_app_data: Found identity entry for destination " + destination_hash.toHex());
		const IdentityEntry& identity_data = (*iter).second;
		return identity_data._app_data;
	}
	else {
		TRACE("Identity::recall_app_data: Unable to find identity entry for destination " + destination_hash.toHex());
		return {Bytes::NONE};
	}
}

// Known destinations on flash: the identities the node learnt from
// announces, without which it cannot check a link proof it relays or a
// signed message it receives, until the destination announces again.
//
// The file is this fork's own (Python Reticulum keeps a msgpack dict), little
// endian: "RKD1", a u16 count, then per entry the 16-byte destination hash,
// the timestamp (an IEEE 754 double), a u8-length packet hash, a u8-length
// public key, a u16-length app data; then a CRC-32 of all of it. Written to a
// temporary file and renamed over the old one, so a power cut while saving
// leaves the previous file whole.
namespace {
	const char KNOWN_MAGIC[4] = {'R', 'K', 'D', '1'};
	const size_t KNOWN_LOAD_MAX = 1024;
	const size_t KNOWN_APP_DATA_MAX = 1024;

	struct KnownWriter {
		RNS::FileStream& stream;
		uint32_t crc = 0;
		bool ok = true;
		void put(const uint8_t* data, size_t length) {
			if (length == 0) return;
			crc = RNS::Utilities::Crc::crc32(crc, data, length);
			if (stream.write(data, length) != length) ok = false;
		}
		void u8(uint8_t v) { put(&v, 1); }
		void u16(uint16_t v) { uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; put(b, 2); }
		void bytes(const RNS::Bytes& b) { put(b.data(), b.size()); }
	};

	struct KnownReader {
		RNS::FileStream& stream;
		uint32_t crc = 0;
		bool ok = true;
		bool get(uint8_t* out, size_t length) {
			for (size_t i = 0; i < length && ok; i++) {
				const int c = stream.read();
				if (c < 0) { ok = false; break; }
				out[i] = (uint8_t)c;
			}
			if (ok && length) crc = RNS::Utilities::Crc::crc32(crc, out, length);
			return ok;
		}
		uint8_t u8() { uint8_t v = 0; get(&v, 1); return v; }
		uint16_t u16() { uint8_t b[2] = {0, 0}; get(b, 2); return (uint16_t)(b[0] | (b[1] << 8)); }
		RNS::Bytes bytes(size_t length) {
			RNS::Bytes out;
			if (length == 0 || !ok) return out;
			uint8_t* buffer = out.writable(length);
			if (!get(buffer, length)) return RNS::Bytes();
			return out;
		}
	};

	void known_paths(char* file, char* temporary, size_t size) {
		snprintf(file, size, "%s/known_destinations", RNS::Reticulum::_storagepath);
		snprintf(temporary, size, "%s/known_destinations.new", RNS::Reticulum::_storagepath);
	}

	// A template, so it needs no name for Identity's private entry type.
	template <typename Entry>
	bool known_entry_fits(const RNS::Bytes& hash, const Entry& entry) {
		return hash.size() == RNS::Type::Reticulum::DESTINATION_LENGTH
			&& entry._public_key.size() == RNS::Type::Identity::KEYSIZE / 8
			&& entry._packet_hash.size() <= 255
			&& entry._app_data.size() <= KNOWN_APP_DATA_MAX;
	}
}

/*static*/ bool Identity::save_known_destinations() {
	if (_saving_known_destinations) return false;
	_saving_known_destinations = true;
	bool success = false;
	try {
		const double save_start = OS::time();
		char file[Type::Reticulum::FILEPATH_MAXSIZE + 32];
		char temporary[Type::Reticulum::FILEPATH_MAXSIZE + 32];
		known_paths(file, temporary, sizeof(file));

		uint16_t count = 0;
		for (auto& [hash, entry] : _known_destinations) {
			if (known_entry_fits(hash, entry) && count < 0xFFFF) count++;
		}

		FileStream stream = OS::open_file(temporary, FileStream::MODE_WRITE);
		if (!stream) {
			ERROR("Could not open the known destinations file for writing");
		}
		else {
			KnownWriter w{stream};
			w.put((const uint8_t*)KNOWN_MAGIC, sizeof(KNOWN_MAGIC));
			w.u16(count);
			uint16_t written = 0;
			for (auto& [hash, entry] : _known_destinations) {
				if (written == count) break;
				if (!known_entry_fits(hash, entry)) continue;
				w.bytes(hash);
				uint8_t timestamp[8];
				memcpy(timestamp, &entry._timestamp, sizeof(timestamp));
				w.put(timestamp, sizeof(timestamp));
				w.u8((uint8_t)entry._packet_hash.size());
				w.bytes(entry._packet_hash);
				w.u8((uint8_t)entry._public_key.size());
				w.bytes(entry._public_key);
				w.u16((uint16_t)entry._app_data.size());
				w.bytes(entry._app_data);
				written++;
			}
			const uint32_t crc = w.crc;
			const uint8_t trailer[4] = {(uint8_t)crc, (uint8_t)(crc >> 8), (uint8_t)(crc >> 16), (uint8_t)(crc >> 24)};
			const bool trailer_ok = stream.write(trailer, sizeof(trailer)) == sizeof(trailer);
			stream.close();
			if (w.ok && trailer_ok && OS::rename_file(temporary, file)) {
				success = true;
				DEBUGF("Saved %u known destinations in %d ms", (unsigned)count, (int)((OS::time() - save_start) * 1000));
			}
			else {
				ERROR("Could not save the known destinations");
				OS::remove_file(temporary);
			}
		}
	}
	catch (std::exception& e) {
		ERRORF("Error while saving known destinations to disk, the contained exception was: %s", e.what());
	}
	_saving_known_destinations = false;
	return success;
}

/*static*/ void Identity::load_known_destinations() {
	try {
		char file[Type::Reticulum::FILEPATH_MAXSIZE + 32];
		char temporary[Type::Reticulum::FILEPATH_MAXSIZE + 32];
		known_paths(file, temporary, sizeof(file));
		if (!OS::file_exists(file)) {
			VERBOSE("No known destinations file, none loaded");
			return;
		}
		FileStream stream = OS::open_file(file, FileStream::MODE_READ);
		if (!stream) return;
		KnownReader r{stream};
		uint8_t magic[4];
		r.get(magic, sizeof(magic));
		const uint16_t count = r.u16();
		if (!r.ok || memcmp(magic, KNOWN_MAGIC, sizeof(magic)) != 0 || count > KNOWN_LOAD_MAX) {
			ERROR("The known destinations file is not one this firmware wrote; ignored");
			stream.close();
			return;
		}
		std::vector<std::pair<Bytes, IdentityEntry>> loaded;
		loaded.reserve(count);
		for (uint16_t i = 0; i < count && r.ok; i++) {
			Bytes hash = r.bytes(Type::Reticulum::DESTINATION_LENGTH);
			uint8_t timestamp_bytes[8] = {0};
			r.get(timestamp_bytes, sizeof(timestamp_bytes));
			double timestamp = 0;
			memcpy(&timestamp, timestamp_bytes, sizeof(timestamp));
			Bytes packet_hash = r.bytes(r.u8());
			const uint8_t key_length = r.u8();
			if (key_length != Type::Identity::KEYSIZE / 8) { r.ok = false; break; }
			Bytes public_key = r.bytes(key_length);
			const uint16_t app_length = r.u16();
			if (app_length > KNOWN_APP_DATA_MAX) { r.ok = false; break; }
			Bytes app_data = r.bytes(app_length);
			if (r.ok) loaded.push_back({hash, IdentityEntry(timestamp, packet_hash, public_key, app_data)});
		}
		const uint32_t crc = r.crc;
		uint8_t trailer[4] = {0};
		const bool trailer_ok = r.ok && r.get(trailer, sizeof(trailer));
		stream.close();
		const uint32_t stored = (uint32_t)trailer[0] | ((uint32_t)trailer[1] << 8) | ((uint32_t)trailer[2] << 16) | ((uint32_t)trailer[3] << 24);
		if (!trailer_ok || stored != crc) {
			ERROR("The known destinations file is damaged; ignored");
			return;
		}
		size_t added = 0;
		for (auto& [hash, entry] : loaded) {
			// What the node learnt since it started is newer than the file.
			if (_known_destinations.insert({hash, entry}).second) added++;
		}
		VERBOSEF("Loaded %u known destinations from storage", (unsigned)added);
	}
	catch (std::exception& e) {
		ERRORF("Error while loading known destinations, the contained exception was: %s", e.what());
	}
}

/*static*/ void Identity::cull_known_destinations() {
	TRACE("Transport::cull_path_table()");
	// Keep at least as many as the path table holds: relaying a link
	// request's proof needs the destination's identity, so a destination
	// with a path but no identity has links through this node fail.
	const size_t keep = std::max((size_t)_known_destinations_maxsize, (size_t)Transport::path_table_maxsize());
	if (_known_destinations.size() > keep) {
		// Identities of destinations with no path go first, then the rest,
		// each oldest first. By age alone, a stream of new destinations
		// took the identity of one the path table still kept (it keeps the
		// near ones longest), and links through the node to it failed.
		struct Candidate { Bytes destination_hash; double timestamp; bool has_path; };
		const auto& paths = Transport::get_destination_table();
		std::vector<Candidate> candidates;
		candidates.reserve(_known_destinations.size());
		for (const auto& [destination_hash, identity_entry] : _known_destinations) {
			candidates.push_back({destination_hash, identity_entry._timestamp, paths.find(destination_hash) != paths.end()});
		}
		std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
			if (left.has_path != right.has_path) return !left.has_path;
			return left.timestamp < right.timestamp;
		});
		uint16_t count = 0;
		for (const auto& candidate : candidates) {
			if (_known_destinations.size() <= keep) {
				break;
			}
			TRACE("Identity::cull_known_destinations: Removing destination " + candidate.destination_hash.toHex() + " from known destinations");
			if (_known_destinations.erase(candidate.destination_hash) < 1) {
				WARNING("Failed to remove destination " + candidate.destination_hash.toHex() + " from known destinations");
			}
			++count;
		}
		DEBUG("Removed " + std::to_string(count) + " path(s) from known destinations");
	}
}

/*static*/ bool Identity::validate_announce(const Packet& packet) {
	try {
		if (packet.packet_type() == Type::Packet::ANNOUNCE) {
			const bool has_ratchet = packet.context_flag() == Type::Packet::FLAG_SET;
			const size_t ratchet_size = has_ratchet ? RATCHETSIZE/8 : 0;
			const size_t ratchet_offset = KEYSIZE/8 + NAME_HASH_LENGTH/8 + RANDOM_HASH_LENGTH/8;
			const size_t signature_offset = ratchet_offset + ratchet_size;
			const size_t fixed_data_size = signature_offset + SIGLENGTH/8;
			if (packet.data().size() < fixed_data_size) {
				WARNING("Received malformed announce with " + std::to_string(packet.data().size()) +
					" data bytes; expected at least " + std::to_string(fixed_data_size));
				return false;
			}
			Bytes destination_hash = packet.destination_hash();
			//TRACE("Identity::validate_announce: destination_hash: " + packet.destination_hash().toHex());
			Bytes public_key = packet.data().left(KEYSIZE/8);
			//TRACE("Identity::validate_announce: public_key:       " + public_key.toHex());
			Bytes name_hash = packet.data().mid(KEYSIZE/8, NAME_HASH_LENGTH/8);
			//TRACE("Identity::validate_announce: name_hash:        " + name_hash.toHex());
			Bytes random_hash = packet.data().mid(KEYSIZE/8 + NAME_HASH_LENGTH/8, RANDOM_HASH_LENGTH/8);
			//TRACE("Identity::validate_announce: random_hash:      " + random_hash.toHex());
			Bytes ratchet;
			if (has_ratchet) {
				ratchet = packet.data().mid(ratchet_offset, ratchet_size);
			}
			Bytes signature = packet.data().mid(signature_offset, SIGLENGTH/8);
			//TRACE("Identity::validate_announce: signature:        " + signature.toHex());
			Bytes app_data;
			if (packet.data().size() > fixed_data_size) {
				app_data = packet.data().mid(fixed_data_size);
			}
			//TRACE("Identity::validate_announce: app_data:         " + app_data.toHex());
			//TRACE("Identity::validate_announce: app_data text:    " + app_data.toString());

			Bytes signed_data;
			signed_data << packet.destination_hash() << public_key << name_hash << random_hash << ratchet << app_data;
			//TRACE("Identity::validate_announce: signed_data:      " + signed_data.toHex());

			if (packet.data().size() <= fixed_data_size) {
				app_data.clear();
			}

			Identity announced_identity(false);
			announced_identity.load_public_key(public_key);

			if (announced_identity.pub() && announced_identity.validate(signature, signed_data)) {
				Bytes hash_material = name_hash << announced_identity.hash();
				Bytes expected_hash = full_hash(hash_material).left(Type::Reticulum::TRUNCATED_HASHLENGTH/8);
				//TRACE("Identity::validate_announce: destination_hash: " + packet.destination_hash().toHex());
				//TRACE("Identity::validate_announce: expected_hash:    " + expected_hash.toHex());

				if (packet.destination_hash() == expected_hash) {
					// Check if we already have a public key for this destination
					// and make sure the public key is not different.
					auto iter = _known_destinations.find(packet.destination_hash());
					if (iter != _known_destinations.end()) {
						IdentityEntry& identity_entry = (*iter).second;
						if (public_key != identity_entry._public_key) {
							// In reality, this should never occur, but in the odd case
							// that someone manages a hash collision, we reject the announce.
							CRITICAL("Received announce with valid signature and destination hash, but announced public key does not match already known public key.");
							CRITICAL("This may indicate an attempt to modify network paths, or a random hash collision. The announce was rejected.");
							return false;
						}
					}

					remember(packet.get_hash(), packet.destination_hash(), public_key, app_data);

					std::string signal_str;
// TODO
/*
					if packet.rssi != None or packet.snr != None:
						signal_str = " ["
						if packet.rssi != None:
							signal_str += "RSSI "+str(packet.rssi)+"dBm"
							if packet.snr != None:
								signal_str += ", "
						if packet.snr != None:
							signal_str += "SNR "+str(packet.snr)+"dB"
						signal_str += "]"
					else:
						signal_str = ""
*/

					if (packet.transport_id()) {
						TRACE("Valid announce for " + packet.destination_hash().toHex() + " " + std::to_string(packet.hops()) + " hops away, received via " + packet.transport_id().toHex() + " on " + packet.receiving_interface().toString() + signal_str);
					}
					else {
						TRACE("Valid announce for " + packet.destination_hash().toHex() + " " + std::to_string(packet.hops()) + " hops away, received on " + packet.receiving_interface().toString() + signal_str);
					}

					return true;
				}
				else {
					DEBUG("Received invalid announce for " + packet.destination_hash().toHex() + ": Destination mismatch.");
					return false;
				}
			}
			else {
				DEBUG("Received invalid announce for " + packet.destination_hash().toHex() + ": Invalid signature.");
				return false;
			}
		}
	}
	catch (std::exception& e) {
		ERROR("Error occurred while validating announce. The contained exception was: " + std::string(e.what()));
		return false;
	}
	return false;
}

/*static*/ void Identity::persist_data() {
	if (!Transport::reticulum() || !Transport::reticulum().is_connected_to_shared_instance()) {
		save_known_destinations();
	}
}

/*static*/ void Identity::exit_handler() {
	persist_data();
}

/*
Encrypts information for the identity.

:param plaintext: The plaintext to be encrypted as *bytes*.
:returns: Ciphertext token as *bytes*.
:raises: *KeyError* if the instance does not hold a public key.
*/
const Bytes Identity::encrypt(const Bytes& plaintext) const {
	assert(_object);
	TRACE("Identity::encrypt: encrypting data...");
	if (!_object->_pub) {
		throw std::runtime_error("Encryption failed because identity does not hold a public key");
	}
	Cryptography::X25519PrivateKey::Ptr ephemeral_key = Cryptography::X25519PrivateKey::generate();
	Bytes ephemeral_pub_bytes = ephemeral_key->public_key()->public_bytes();
	TRACE("Identity::encrypt: ephemeral public key: " + ephemeral_pub_bytes.toHex());

	// CRYPTO: create shared key for key exchange using own public key
	//shared_key = ephemeral_key.exchange(self.pub)
	Bytes shared_key = ephemeral_key->exchange(_object->_pub_bytes);
	TRACE("Identity::encrypt: shared key:           " + shared_key.toHex());

	Bytes derived_key = Cryptography::hkdf(
		DERIVED_KEY_LENGTH,
		shared_key,
		get_salt(),
		get_context()
	);
	TRACE("Identity::encrypt: derived key:          " + derived_key.toHex());

	Cryptography::Token token(derived_key);
	TRACE("Identity::encrypt: Token encrypting data of length " + std::to_string(plaintext.size()));
	TRACE("Identity::encrypt: plaintext:  " + plaintext.toHex());
	Bytes ciphertext = token.encrypt(plaintext);
	TRACE("Identity::encrypt: ciphertext: " + ciphertext.toHex());

	return ephemeral_pub_bytes + ciphertext;
}


/*
Decrypts information for the identity.

:param ciphertext: The ciphertext to be decrypted as *bytes*.
:returns: Plaintext as *bytes*, or *None* if decryption fails.
:raises: *KeyError* if the instance does not hold a private key.
*/
const Bytes Identity::decrypt(const Bytes& ciphertext_token) const {
	assert(_object);
	TRACE("Identity::decrypt: decrypting data...");
	if (!_object->_prv) {
		throw std::runtime_error("Decryption failed because identity does not hold a private key");
	}
	if (ciphertext_token.size() <= Type::Identity::KEYSIZE/8/2) {
		DEBUG("Decryption failed because the token size " + std::to_string(ciphertext_token.size()) + " was invalid.");
		return {Bytes::NONE};
	}
	Bytes plaintext;
	try {
		Bytes peer_pub_bytes = ciphertext_token.left(Type::Identity::KEYSIZE/8/2);
		//Cryptography::X25519PublicKey::Ptr peer_pub = Cryptography::X25519PublicKey::from_public_bytes(peer_pub_bytes);
		TRACE("Identity::decrypt: peer public key:      " + peer_pub_bytes.toHex());

		// CRYPTO: create shared key for key exchange using peer public key
		//shared_key = _object->_prv->exchange(peer_pub);
		Bytes shared_key = _object->_prv->exchange(peer_pub_bytes);
		TRACE("Identity::decrypt: shared key:           " + shared_key.toHex());

		Bytes derived_key = Cryptography::hkdf(
			DERIVED_KEY_LENGTH,
			shared_key,
			get_salt(),
			get_context()
		);
		TRACE("Identity::decrypt: derived key:          " + derived_key.toHex());

		Cryptography::Token token(derived_key);
		//ciphertext = ciphertext_token[Identity.KEYSIZE//8//2:]
		Bytes ciphertext(ciphertext_token.mid(Type::Identity::KEYSIZE/8/2));
		TRACE("Identity::decrypt: Token decrypting data of length " + std::to_string(ciphertext.size()));
		TRACE("Identity::decrypt: ciphertext: " + ciphertext.toHex());
		plaintext = token.decrypt(ciphertext);
		TRACE("Identity::decrypt: plaintext:  " + plaintext.toHex());
		//TRACE("Identity::decrypt: Token decrypted data of length " + std::to_string(plaintext.size()));
	}
	catch (std::exception& e) {
		DEBUG("Decryption by " + toString() + " failed: " + e.what());
	}
		
	return plaintext;
}

/*
Signs information by the identity.

:param message: The message to be signed as *bytes*.
:returns: Signature as *bytes*.
:raises: *KeyError* if the instance does not hold a private key.
*/
const Bytes Identity::sign(const Bytes& message) const {
	assert(_object);
	if (!_object->_sig_prv) {
		throw std::runtime_error("Signing failed because identity does not hold a private key");
	}
	try {
		return _object->_sig_prv->sign(message);
	}
	catch (std::exception& e) {
		ERROR("The identity " + toString() + " could not sign the requested message. The contained exception was: " + e.what());
		throw e;
	}
}

/*
Validates the signature of a signed message.

:param signature: The signature to be validated as *bytes*.
:param message: The message to be validated as *bytes*.
:returns: True if the signature is valid, otherwise False.
:raises: *KeyError* if the instance does not hold a public key.
*/
bool Identity::validate(const Bytes& signature, const Bytes& message) const {
	assert(_object);
	if (_object->_pub && _object->_sig_pub) {
		try {
			TRACE("Identity::validate: Attempting to verify signature: " + signature.toHex() + " and message: " + message.toHex());
			return _object->_sig_pub->verify(signature, message);
		}
		catch (std::exception& e) {
			return false;
		}
	}
	else {
		throw std::runtime_error("Signature validation failed because identity does not hold a public key");
	}
}

void Identity::prove(const Packet& packet, const Destination& destination /*= {Type::NONE}*/) const {
	assert(_object);
	Bytes signature(sign(packet.packet_hash()));
	Bytes proof_data;
	if (RNS::Reticulum::should_use_implicit_proof()) {
		proof_data = signature;
		TRACE("Identity::prove: implicit proof data: " + proof_data.toHex());
	}
	else {
		proof_data = packet.packet_hash() + signature;
		TRACE("Identity::prove: explicit proof data: " + proof_data.toHex());
	}
	
	if (!destination) {
		TRACE("Identity::prove: proving packet with proof destination...");
		ProofDestination proof_destination = packet.generate_proof_destination();
		Packet proof(proof_destination, packet.receiving_interface(), proof_data, Type::Packet::PROOF);
		proof.send();
	}
	else {
		TRACE("Identity::prove: proving packet with specified destination...");
		Packet proof(destination, packet.receiving_interface(), proof_data, Type::Packet::PROOF);
		proof.send();
	}
}

void Identity::prove(const Packet& packet) const {
	prove(packet, {Type::NONE});
}
