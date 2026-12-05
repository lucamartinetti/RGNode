#pragma once

// The little MessagePack a link speaks (Link.cpp), and a tunnel synthesis
// extension (a map; Transport.cpp): a link's RTT, and a request
// ([time, path hash, data]) or a response ([request id, data]), written the
// way Reticulum's umsgpack writes them (floats as float64, bytes as bin) and
// read whatever way a peer wrote them. Every read checks what is left; a
// malformed input makes the reader fail, never read past the end. It
// replaces the MsgPack library (and ArxContainer, ArxTypeTraits, DebugLog),
// which Link.cpp alone used.

#include "../Bytes.h"

#include <stdint.h>
#include <string.h>
#include <string>

namespace RNS { namespace Utilities { namespace Pack {

	class Writer {
	public:
		void nil() { _out << (uint8_t)0xc0; }

		void float64(double value) {
			uint64_t bits;
			memcpy(&bits, &value, sizeof(bits));
			_out << (uint8_t)0xcb;
			big_endian(bits, 8);
		}

		void array(size_t count) {
			if (count < 16) { _out << (uint8_t)(0x90 | count); }
			else if (count <= 0xffff) { _out << (uint8_t)0xdc; big_endian(count, 2); }
			else { _out << (uint8_t)0xdd; big_endian(count, 4); }
		}

		void bin(const Bytes& data) {
			const size_t size = data.size();
			if (size <= 0xff) { _out << (uint8_t)0xc4; big_endian(size, 1); }
			else if (size <= 0xffff) { _out << (uint8_t)0xc5; big_endian(size, 2); }
			else { _out << (uint8_t)0xc6; big_endian(size, 4); }
			if (size) _out << data;
		}

		void map(size_t count) {
			if (count < 16) { _out << (uint8_t)(0x80 | count); }
			else if (count <= 0xffff) { _out << (uint8_t)0xde; big_endian(count, 2); }
			else { _out << (uint8_t)0xdf; big_endian(count, 4); }
		}

		// A whole number, at least 0, in the smallest form (as umsgpack).
		void whole(uint64_t value) {
			if (value <= 0x7f) { _out << (uint8_t)value; }
			else if (value <= 0xff) { _out << (uint8_t)0xcc; big_endian(value, 1); }
			else if (value <= 0xffff) { _out << (uint8_t)0xcd; big_endian(value, 2); }
			else if (value <= 0xffffffffULL) { _out << (uint8_t)0xce; big_endian(value, 4); }
			else { _out << (uint8_t)0xcf; big_endian(value, 8); }
		}

		void flag(bool value) { _out << (uint8_t)(value ? 0xc3 : 0xc2); }

		void str(const std::string& text) {
			const size_t size = text.size();
			if (size < 32) { _out << (uint8_t)(0xa0 | size); }
			else if (size <= 0xff) { _out << (uint8_t)0xd9; big_endian(size, 1); }
			else if (size <= 0xffff) { _out << (uint8_t)0xda; big_endian(size, 2); }
			else { _out << (uint8_t)0xdb; big_endian(size, 4); }
			if (size) _out << Bytes((const uint8_t*)text.data(), size);
		}

		// bin, or nil for an absent value (as umsgpack writes None).
		void bin_or_nil(const Bytes& data) {
			if (data) bin(data); else nil();
		}

		const Bytes& bytes() const { return _out; }

	private:
		void big_endian(uint64_t value, int width) {
			for (int i = width - 1; i >= 0; i--) _out << (uint8_t)(value >> (8 * i));
		}
		Bytes _out;
	};

	class Reader {
	public:
		// Holds its own reference to the bytes (Bytes shares its buffer), so
		// a temporary may be passed.
		explicit Reader(const Bytes& in) : _bytes(in), _data(_bytes.data()), _size(_bytes.size()) {}

		bool ok() const { return _ok; }
		bool at_end() const { return _at == _size; }

		bool array(size_t& count) {
			uint8_t head;
			if (!byte(head)) return false;
			if ((head & 0xf0) == 0x90) { count = head & 0x0f; return true; }
			if (head == 0xdc) return length(2, count);
			if (head == 0xdd) return length(4, count);
			return fail();
		}

		bool map(size_t& count) {
			uint8_t head;
			if (!byte(head)) return false;
			if ((head & 0xf0) == 0x80) { count = head & 0x0f; return true; }
			if (head == 0xde) return length(2, count);
			if (head == 0xdf) return length(4, count);
			return fail();
		}

		// What kind the next value is, without reading it.
		enum Kind { KIND_NONE, KIND_NIL, KIND_FLAG, KIND_INTEGER, KIND_FLOAT, KIND_STRING, KIND_BINARY, KIND_ARRAY, KIND_MAP, KIND_OTHER };
		Kind peek() const {
			if (!_ok || _at >= _size) return KIND_NONE;
			const uint8_t head = _data[_at];
			if (head <= 0x7f || head >= 0xe0 || (head >= 0xcc && head <= 0xd3)) return KIND_INTEGER;
			if ((head & 0xf0) == 0x80 || head == 0xde || head == 0xdf) return KIND_MAP;
			if ((head & 0xf0) == 0x90 || head == 0xdc || head == 0xdd) return KIND_ARRAY;
			if ((head & 0xe0) == 0xa0 || (head >= 0xd9 && head <= 0xdb)) return KIND_STRING;
			if (head >= 0xc4 && head <= 0xc6) return KIND_BINARY;
			if (head == 0xca || head == 0xcb) return KIND_FLOAT;
			if (head == 0xc2 || head == 0xc3) return KIND_FLAG;
			if (head == 0xc0) return KIND_NIL;
			return KIND_OTHER;
		}

		bool flag(bool& value) {
			uint8_t head;
			if (!byte(head)) return false;
			if (head == 0xc2 || head == 0xc3) { value = head == 0xc3; return true; }
			return fail();
		}

		// A str (not bin), as text.
		bool str(std::string& out) {
			if (peek() != KIND_STRING) return fail();
			Bytes raw;
			if (!bin(raw)) return false;
			out.assign((const char*)raw.data(), raw.size());
			return true;
		}

		// Passes over the next value, whatever it is, nested ones included
		// (up to a depth, so a crafted input cannot run the stack out).
		bool skip(int depth = 0) {
			if (depth > 8) return fail();
			size_t count = 0;
			Bytes ignored;
			double number_ignored;
			bool flag_ignored;
			switch (peek()) {
			case KIND_NIL: { uint8_t b; return byte(b); }
			case KIND_FLAG: return flag(flag_ignored);
			case KIND_INTEGER: case KIND_FLOAT: return number(number_ignored);
			case KIND_STRING: case KIND_BINARY: return bin(ignored);
			case KIND_ARRAY:
				if (!array(count)) return false;
				for (size_t i = 0; i < count; i++) if (!skip(depth + 1)) return false;
				return true;
			case KIND_MAP:
				if (!map(count)) return false;
				for (size_t i = 0; i < 2 * count; i++) if (!skip(depth + 1)) return false;
				return true;
			default: return fail();
			}
		}

		// A number of any MessagePack kind (float, or a whole number), as a double.
		bool number(double& value) {
			uint8_t head;
			if (!byte(head)) return false;
			if (head <= 0x7f) { value = head; return true; }
			if (head >= 0xe0) { value = (int8_t)head; return true; }
			uint64_t raw;
			switch (head) {
			case 0xca: { if (!big_endian(4, raw)) return false; uint32_t b = (uint32_t)raw; float f; memcpy(&f, &b, 4); value = f; return true; }
			case 0xcb: { if (!big_endian(8, raw)) return false; double d; memcpy(&d, &raw, 8); value = d; return true; }
			case 0xcc: if (!big_endian(1, raw)) return false; value = (double)raw; return true;
			case 0xcd: if (!big_endian(2, raw)) return false; value = (double)raw; return true;
			case 0xce: if (!big_endian(4, raw)) return false; value = (double)raw; return true;
			case 0xcf: if (!big_endian(8, raw)) return false; value = (double)raw; return true;
			case 0xd0: if (!big_endian(1, raw)) return false; value = (int8_t)raw; return true;
			case 0xd1: if (!big_endian(2, raw)) return false; value = (int16_t)raw; return true;
			case 0xd2: if (!big_endian(4, raw)) return false; value = (int32_t)raw; return true;
			case 0xd3: if (!big_endian(8, raw)) return false; value = (double)(int64_t)raw; return true;
			default: return fail();
			}
		}

		// bin (or str: some writers use it for bytes), or nil as empty.
		bool bin(Bytes& out) {
			uint8_t head;
			if (!byte(head)) return false;
			size_t size = 0;
			if (head == 0xc0) { out = Bytes(); return true; }
			if ((head & 0xe0) == 0xa0) { size = head & 0x1f; }
			else if (head == 0xc4 || head == 0xd9) { if (!length(1, size)) return false; }
			else if (head == 0xc5 || head == 0xda) { if (!length(2, size)) return false; }
			else if (head == 0xc6 || head == 0xdb) { if (!length(4, size)) return false; }
			else return fail();
			if (size > _size - _at) return fail();
			out = size ? Bytes(_data + _at, size) : Bytes();
			_at += size;
			return true;
		}

	private:
		bool fail() { _ok = false; return false; }
		bool byte(uint8_t& out) {
			if (!_ok || _at >= _size) return fail();
			out = _data[_at++];
			return true;
		}
		bool big_endian(int width, uint64_t& out) {
			if (!_ok || (size_t)width > _size - _at) return fail();
			out = 0;
			for (int i = 0; i < width; i++) out = (out << 8) | _data[_at++];
			return true;
		}
		bool length(int width, size_t& out) {
			uint64_t raw;
			if (!big_endian(width, raw)) return false;
			out = (size_t)raw;
			return true;
		}
		const Bytes _bytes;
		const uint8_t* _data;
		size_t _size;
		size_t _at = 0;
		bool _ok = true;
	};

} } }
