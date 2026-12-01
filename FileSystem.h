#pragma once

#ifdef HAS_RNS

#include <FileSystem.h>
#include <FileStream.h>
#include <Bytes.h>
#include <Type.h>

#include <Stream.h>

#include "Boards.h"

#if MCU_VARIANT == MCU_ESP32 && !defined(USE_FLASHFS)
// The ESP32 builds: LittleFS through ESP-IDF's VFS and POSIX calls
// (PosixFileSystem.h, FileSystemEsp32.cpp), not Arduino's LittleFS and FS.
#define RTNODE_POSIX_FS 1
#include "PosixFileSystem.h"

class FileSystem : public PosixFileSystem {

public:
	FileSystem() : PosixFileSystem("") {}

	bool init();
	bool format();
	bool reformat();

public:
	// As PosixFileSystem, timed for ResourceMonitor's flash-operation log.
	size_t write_file(const char* file_path, const RNS::Bytes& data) override;
	bool remove_file(const char* file_path) override;
	bool rename_file(const char* from_file_path, const char* to_file_path) override;
	bool create_directory(const char* directory_path) override;
	bool remove_directory(const char* directory_path) override;
	size_t storage_size() override;
	size_t storage_available() override;

};

#else

class FileSystem : public RNS::FileSystemImpl {

public:
	FileSystem() {}

	bool init();
	bool format();
	bool reformat();

	// CBA Debug
	static void listDir(const char* dir, const char* prefix = "");
	static void dumpDir(const char* dir);

public:
	virtual bool file_exists(const char* file_path);
	virtual size_t read_file(const char* file_path, RNS::Bytes& data);
	virtual size_t write_file(const char* file_path, const RNS::Bytes& data);
	virtual RNS::FileStream open_file(const char* file_path, RNS::FileStream::MODE file_mode);
	virtual bool remove_file(const char* file_path);
	virtual bool rename_file(const char* from_file_path, const char* to_file_path);
	virtual bool directory_exists(const char* directory_path);
	virtual bool create_directory(const char* directory_path);
	virtual bool remove_directory(const char* directory_path);
	virtual std::list<std::string> list_directory(const char* directory_path);
	virtual size_t storage_size();
	virtual size_t storage_available();

};

#endif

#endif
