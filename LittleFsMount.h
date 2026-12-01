// LittleFsMount.h: LittleFS on the "spiffs" partition, at the root of
// ESP-IDF's VFS, mounted as Arduino's LittleFS.begin(formatOnFail, "") mounts
// it (the same esp_littlefs component and settings), without Arduino.
// FileSystemEsp32.cpp mounts the node's files with it; tests/qemu_upgrade's
// storage build does too, against flash Arduino's library wrote.
#pragma once

#if defined(ESP32)

#include <esp_littlefs.h>

namespace littlefs_mount {

static const char* const PARTITION = "spiffs";

// Registers and mounts; ESP_FAIL when the partition holds no filesystem this
// can mount (format() and try again, as Arduino's begin(true) does).
inline esp_err_t mount() {
	if (esp_littlefs_mounted(PARTITION)) return ESP_OK;
	esp_vfs_littlefs_conf_t conf = {};
	conf.base_path = "";
	conf.partition_label = PARTITION;
	conf.partition = NULL;
	conf.format_if_mount_failed = false;
	conf.read_only = false;
	conf.dont_mount = false;
	conf.grow_on_mount = true;
	return esp_vfs_littlefs_register(&conf);
}

inline esp_err_t format() { return esp_littlefs_format(PARTITION); }

inline bool info(size_t& total, size_t& used) { return esp_littlefs_info(PARTITION, &total, &used) == ESP_OK; }

}  // namespace littlefs_mount

#endif
