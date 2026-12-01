// The ESP32 builds' FileSystem: LittleFS on the "spiffs" partition through
// ESP-IDF's VFS at the root, and PosixFileSystem.h over it (no Arduino LittleFS
// or FS). It mounts as Arduino's LittleFS.begin(true, "") did, with the same
// component (joltwallet's esp_littlefs) and settings, so a node's files read
// back as they were (tests/qemu_upgrade).
#include "FileSystem.h"

#if defined(HAS_RNS) && defined(RTNODE_POSIX_FS)

#include "ResourceMonitor.h"

#include <Arduino.h>   // disableCore0WDT(), as Arduino's LittleFS.format()
#include <Log.h>
#include "LittleFsMount.h"

// Arduino's LittleFS.begin(formatOnFail = true, basePath = ""): mount; when
// that fails, format and mount again (LittleFsMount.h).
static bool mount() {
	esp_err_t err = littlefs_mount::mount();
	if (err == ESP_FAIL) {
		HEAD("LittleFS could not be mounted; formatting", RNS::LOG_CRITICAL);
		disableCore0WDT();
		const esp_err_t formatted = littlefs_mount::format();
		enableCore0WDT();
		if (formatted == ESP_OK) {
			err = littlefs_mount::mount();
		}
	}
	return err == ESP_OK;
}

bool FileSystem::init() {
	TRACE("Initializing filesystem...");
	try {
		INFO("LittleFS mounting filesystem");
		if (!mount()) {
			ERROR("LittleFS filesystem mount failed");
			return false;
		}
		DEBUG("LittleFS filesystem is ready");

		// Ensure filesystem is writable and reformat if not
		RNS::Bytes test("test");
		if (write_file("/test", test) < 4) {
			HEAD("Failed to write test file, filesystem is being reformatted...", RNS::LOG_CRITICAL);
			reformat();
		}
		else {
			remove_file("/test");
		}

		// Ensure cache directory exists before Transport starts.
		if (!directory_exists("/cache")) {
			if (!create_directory("/cache")) {
				HEAD("Failed to create /cache directory — packet cache will be unavailable", RNS::LOG_CRITICAL);
			}
		}
	}
	catch (std::exception& e) {
		return false;
	}
	TRACE("Finished initializing");
	return true;
}

bool FileSystem::format() {
	INFO("Formatting filesystem...");
	disableCore0WDT();
	const esp_err_t err = littlefs_mount::format();
	enableCore0WDT();
	if (err != ESP_OK) {
		ERROR("Format failed!");
		return false;
	}
	return true;
}

// As before: the EEPROM file and the transport identity are kept across.
bool FileSystem::reformat() {
	INFO("Reformatting filesystem...");
	try {
		RNS::Bytes eeprom;
		read_file("/eeprom", eeprom);
		RNS::Bytes transport_identity;
		read_file("/transport_identity", transport_identity);
		if (!format()) {
			return false;
		}
		if (eeprom) {
			write_file("/eeprom", eeprom);
		}
		if (transport_identity) {
			write_file("/transport_identity", transport_identity);
		}
		return true;
	}
	catch (std::exception& e) {
		ERROR("FileSystem reformat Exception: " + std::string(e.what()));
	}
	return false;
}

size_t FileSystem::write_file(const char* file_path, const RNS::Bytes& data) {
	res::FlashOp res_flash("write", file_path);
	return PosixFileSystem::write_file(file_path, data);
}

bool FileSystem::remove_file(const char* file_path) {
	res::FlashOp res_flash("remove", file_path);
	return PosixFileSystem::remove_file(file_path);
}

bool FileSystem::rename_file(const char* from_file_path, const char* to_file_path) {
	res::FlashOp res_flash("rename", to_file_path);
	return PosixFileSystem::rename_file(from_file_path, to_file_path);
}

bool FileSystem::create_directory(const char* directory_path) {
	res::FlashOp res_flash("mkdir", directory_path);
	if (!PosixFileSystem::create_directory(directory_path)) {
		ERROR("create_directory: failed to create directory " + std::string(directory_path));
		return false;
	}
	return true;
}

bool FileSystem::remove_directory(const char* directory_path) {
	res::FlashOp res_flash("rmdir", directory_path);
	if (!PosixFileSystem::remove_directory(directory_path)) {
		ERROR("remove_directory: failed to remove directory " + std::string(directory_path));
		return false;
	}
	return true;
}

size_t FileSystem::storage_size() {
	size_t total = 0, used = 0;
	return littlefs_mount::info(total, used) ? total : 0;
}

size_t FileSystem::storage_available() {
	size_t total = 0, used = 0;
	return littlefs_mount::info(total, used) ? total - used : 0;
}

#endif
