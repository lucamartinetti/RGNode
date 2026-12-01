// PosixFileSystem.h: the Reticulum stack's files (RNS::FileSystemImpl) over
// POSIX calls, with no Arduino in it (PLATFORM.md, step 4).
//
// On the board FileSystem (FileSystem.cpp) mounts LittleFS through ESP-IDF's
// VFS, at the root as before, and uses this; on a host the same code runs
// against a directory (tests/host/test_posix_filesystem.cpp). Paths are the
// stack's ("/transport_identity", "/cache/<hash>"), under the root given.
//
// A whole file is written to "<path>.new" and renamed over the old one
// (atomic on LittleFS), where before the old file was removed first and a
// power cut in between lost it.
#pragma once

// The library's FileSystem.h and FileStream.h (RNS::FileSystemImpl), by way
// of Utilities/OS.h: the firmware has headers of the same names.
#include <Utilities/OS.h>
#include <Bytes.h>

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <list>
#include <string>

class PosixFileStream : public RNS::FileStreamImpl {
public:
	PosixFileStream(FILE* file, const std::string& name) : _file(file), _name(name) {}
	virtual ~PosixFileStream() { close(); }

	const char* name() override { return _name.c_str(); }
	size_t size() override {
		if (!_file) return 0;
		const long at = ftell(_file);
		if (at < 0 || fseek(_file, 0, SEEK_END) != 0) return 0;
		const long end = ftell(_file);
		fseek(_file, at, SEEK_SET);
		return end < 0 ? 0 : (size_t)end;
	}
	void close() override {
		if (_file) {
			fclose(_file);
			_file = nullptr;
		}
	}
	size_t write(uint8_t byte) override { return _file && fputc(byte, _file) != EOF ? 1 : 0; }
	size_t write(const uint8_t* buffer, size_t size) override { return _file && size ? fwrite(buffer, 1, size, _file) : 0; }
	int available() override {
		if (!_file) return 0;
		const long at = ftell(_file);
		const size_t total = size();
		return (at < 0 || (size_t)at >= total) ? 0 : (int)(total - (size_t)at);
	}
	int read() override {
		if (!_file) return -1;
		const int c = fgetc(_file);
		return c == EOF ? -1 : c;
	}
	int peek() override {
		if (!_file) return -1;
		const int c = fgetc(_file);
		if (c == EOF) return -1;
		ungetc(c, _file);
		return c;
	}
	void flush() override { if (_file) fflush(_file); }

private:
	FILE*       _file;
	std::string _name;
};

class PosixFileSystem : public RNS::FileSystemImpl {
public:
	explicit PosixFileSystem(const std::string& root = "") : _root(root) {}

	bool file_exists(const char* file_path) override {
		struct stat st;
		return stat(full(file_path).c_str(), &st) == 0 && S_ISREG(st.st_mode);
	}

	size_t read_file(const char* file_path, RNS::Bytes& data) override {
		const std::string path = full(file_path);
		struct stat st;
		if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return 0;
		FILE* file = fopen(path.c_str(), "rb");
		if (!file) return 0;
		size_t read = 0;
		if (st.st_size > 0) {
			uint8_t* buffer = data.writable((size_t)st.st_size);
			read = fread(buffer, 1, (size_t)st.st_size, file);
			if (read < (size_t)st.st_size) data.resize(read);
		}
		else {
			data.clear();
		}
		fclose(file);
		return read;
	}

	size_t write_file(const char* file_path, const RNS::Bytes& data) override {
		const std::string path = full(file_path);
		make_parent(path);
		const std::string temporary = path + ".new";
		FILE* file = fopen(temporary.c_str(), "wb");
		if (!file) return 0;
		const size_t wrote = data.size() ? fwrite(data.data(), 1, data.size(), file) : 0;
		const bool closed = fclose(file) == 0;
		if (wrote != data.size() || !closed) {
			unlink(temporary.c_str());
			return 0;
		}
		if (rename(temporary.c_str(), path.c_str()) != 0) {
			// A filesystem whose rename does not replace: the old way.
			unlink(path.c_str());
			if (rename(temporary.c_str(), path.c_str()) != 0) {
				unlink(temporary.c_str());
				return 0;
			}
		}
		return wrote;
	}

	RNS::FileStream open_file(const char* file_path, RNS::FileStream::MODE file_mode) override {
		const std::string path = full(file_path);
		const char* mode = nullptr;
		switch (file_mode) {
		case RNS::FileStream::MODE_READ:   mode = "rb"; break;
		case RNS::FileStream::MODE_WRITE:  mode = "wb"; make_parent(path); break;
		case RNS::FileStream::MODE_APPEND: mode = "ab"; make_parent(path); break;
		default: return {RNS::Type::NONE};
		}
		if (file_mode == RNS::FileStream::MODE_READ && !file_exists(file_path)) return {RNS::Type::NONE};
		FILE* file = fopen(path.c_str(), mode);
		if (!file) return {RNS::Type::NONE};
		return RNS::FileStream(new PosixFileStream(file, file_path));
	}

	bool remove_file(const char* file_path) override { return unlink(full(file_path).c_str()) == 0; }

	bool rename_file(const char* from_file_path, const char* to_file_path) override {
		const std::string from = full(from_file_path), to = full(to_file_path);
		if (rename(from.c_str(), to.c_str()) == 0) return true;
		struct stat st;
		if (stat(to.c_str(), &st) == 0 && unlink(to.c_str()) == 0) return rename(from.c_str(), to.c_str()) == 0;
		return false;
	}

	bool directory_exists(const char* directory_path) override {
		struct stat st;
		return stat(full(directory_path).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
	}

	bool create_directory(const char* directory_path) override {
		return mkdir(full(directory_path).c_str(), 0775) == 0 || directory_exists(directory_path);
	}

	bool remove_directory(const char* directory_path) override { return rmdir(full(directory_path).c_str()) == 0; }

	// The files in a directory (not its subdirectories), by name.
	std::list<std::string> list_directory(const char* directory_path) override {
		std::list<std::string> files;
		const std::string path = full(directory_path);
		DIR* dir = opendir(path.c_str());
		if (!dir) return files;
		while (struct dirent* entry = readdir(dir)) {
			if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
			struct stat st;
			const std::string item = path + "/" + entry->d_name;
			if (stat(item.c_str(), &st) == 0 && S_ISREG(st.st_mode)) files.push_back(entry->d_name);
		}
		closedir(dir);
		return files;
	}

	size_t storage_size() override { return 0; }
	size_t storage_available() override { return 0; }

protected:
	std::string full(const char* path) const { return _root + (path ? path : ""); }

	// The directory a file goes in, made if missing (one level, as before).
	void make_parent(const std::string& path) {
		const size_t slash = path.find_last_of('/');
		if (slash == std::string::npos || slash == 0 || slash < _root.size()) return;
		const std::string parent = path.substr(0, slash);
		struct stat st;
		if (stat(parent.c_str(), &st) != 0) mkdir(parent.c_str(), 0775);
	}

	std::string _root;
};
