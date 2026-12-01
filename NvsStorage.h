// NvsStorage.h: the firmware's settings in NVS through ESP-IDF, in place of
// Arduino's EEPROM and Preferences libraries (PLATFORM.md, step 4).
//
// Drop-in: the same class and object names and the methods the firmware
// calls, writing NVS exactly as Arduino's libraries do, so a node's settings
// carry over both ways:
//
//   EEPROM       RNode's settings image: one blob, key "eeprom" in namespace
//                "eeprom", kept in RAM between begin() and commit() (Arduino's
//                EEPROMClass); a new or grown image is filled with 0xFF.
//   Preferences  one NVS namespace; put* writes the NVS type Arduino's
//                Preferences writes (u8, u16, u32, blob) and commits at once.
//
// tests/qemu_upgrade checks it on the emulated S3: what Arduino's libraries
// wrote reads back the same through these, and the other way.
#pragma once

#if defined(ESP32)

#include <nvs.h>
#include <nvs_flash.h>

#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace nvs_storage {

	// NVS is started by Arduino's core today; once it is not, this does it.
	// Never erases: a partition that cannot start is left as it is.
	inline void ensure_started() {
		static bool tried = false;
		if (!tried) {
			tried = true;
			nvs_flash_init();
		}
	}

}

class NvsEeprom {
public:
	explicit NvsEeprom(const char* name) : _name(name) {}

	bool begin(size_t size) {
		if (!size) return false;
		nvs_storage::ensure_started();
		if (!_open && nvs_open(_name, NVS_READWRITE, &_handle) != ESP_OK) return false;
		_open = true;
		size_t stored = 0;
		const esp_err_t found = nvs_get_blob(_handle, _name, nullptr, &stored);
		if (found != ESP_OK && found != ESP_ERR_NVS_NOT_FOUND) return false;
		uint8_t* data = new (std::nothrow) uint8_t[size];
		if (!data) return false;
		memset(data, 0xFF, size);
		if (found == ESP_OK && stored > 0) {
			// A smaller image is extended with 0xFF, a larger one cut, as
			// Arduino's EEPROMClass::begin() does.
			uint8_t* old = new (std::nothrow) uint8_t[stored];
			if (!old) { delete[] data; return false; }
			if (nvs_get_blob(_handle, _name, old, &stored) == ESP_OK) {
				memcpy(data, old, stored < size ? stored : size);
			}
			delete[] old;
		}
		if (stored != size) {
			if (nvs_set_blob(_handle, _name, data, size) != ESP_OK || nvs_commit(_handle) != ESP_OK) {
				delete[] data;
				return false;
			}
		}
		delete[] _data;
		_data = data;
		_size = size;
		_dirty = false;
		return true;
	}

	uint8_t read(int address) const {
		if (!_data || address < 0 || (size_t)address >= _size) return 0;
		return _data[address];
	}

	void write(int address, uint8_t value) {
		if (!_data || address < 0 || (size_t)address >= _size) return;
		if (_data[address] != value) {
			_data[address] = value;
			_dirty = true;
		}
	}

	bool commit() {
		if (!_size || !_open) return false;
		if (!_dirty) return true;
		if (nvs_set_blob(_handle, _name, _data, _size) != ESP_OK || nvs_commit(_handle) != ESP_OK) return false;
		_dirty = false;
		return true;
	}

	size_t length() const { return _size; }

private:
	const char*  _name;
	nvs_handle_t _handle = 0;
	bool         _open = false;
	uint8_t*     _data = nullptr;
	size_t       _size = 0;
	bool         _dirty = false;
};

// Arduino's object, by the same name.
inline NvsEeprom EEPROM("eeprom");

class Preferences {
public:
	Preferences() {}
	~Preferences() { end(); }
	Preferences(const Preferences&) = delete;
	Preferences& operator=(const Preferences&) = delete;

	bool begin(const char* name, bool read_only = false) {
		if (_started) return false;
		nvs_storage::ensure_started();
		if (nvs_open(name, read_only ? NVS_READONLY : NVS_READWRITE, &_handle) != ESP_OK) return false;
		_read_only = read_only;
		_started = true;
		return true;
	}

	void end() {
		if (!_started) return;
		nvs_close(_handle);
		_started = false;
	}

	bool isKey(const char* key) {
		if (!_started || !key) return false;
		return nvs_find_key(_handle, key, nullptr) == ESP_OK;
	}

	size_t putUChar(const char* key, uint8_t value)   { return writable(key) ? committed(nvs_set_u8(_handle, key, value), 1) : 0; }
	size_t putUShort(const char* key, uint16_t value) { return writable(key) ? committed(nvs_set_u16(_handle, key, value), 2) : 0; }
	size_t putUInt(const char* key, uint32_t value)   { return writable(key) ? committed(nvs_set_u32(_handle, key, value), 4) : 0; }
	size_t putBytes(const char* key, const void* value, size_t length) {
		if (!value || !length || !writable(key)) return 0;
		return committed(nvs_set_blob(_handle, key, value, length), length);
	}

	uint8_t getUChar(const char* key, uint8_t fallback = 0) {
		uint8_t v = fallback;
		if (_started && key && nvs_get_u8(_handle, key, &v) != ESP_OK) v = fallback;
		return v;
	}
	uint16_t getUShort(const char* key, uint16_t fallback = 0) {
		uint16_t v = fallback;
		if (_started && key && nvs_get_u16(_handle, key, &v) != ESP_OK) v = fallback;
		return v;
	}
	uint32_t getUInt(const char* key, uint32_t fallback = 0) {
		uint32_t v = fallback;
		if (_started && key && nvs_get_u32(_handle, key, &v) != ESP_OK) v = fallback;
		return v;
	}
	size_t getBytesLength(const char* key) {
		size_t length = 0;
		if (!_started || !key || nvs_get_blob(_handle, key, nullptr, &length) != ESP_OK) return 0;
		return length;
	}
	size_t getBytes(const char* key, void* buffer, size_t max_length) {
		size_t length = getBytesLength(key);
		if (!length || !buffer || !max_length) return length;
		if (length > max_length) return 0;
		if (nvs_get_blob(_handle, key, buffer, &length) != ESP_OK) return 0;
		return length;
	}

private:
	// As Arduino's put*: refused when not started or read-only; committed at once.
	bool writable(const char* key) const { return _started && key && !_read_only; }
	size_t committed(esp_err_t set, size_t size) {
		if (set != ESP_OK) return 0;
		return nvs_commit(_handle) == ESP_OK ? size : 0;
	}

	nvs_handle_t _handle = 0;
	bool         _started = false;
	bool         _read_only = false;
};

#endif
