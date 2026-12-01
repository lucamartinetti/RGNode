// PosixFileSystem.h, which the board now runs its files through (over
// LittleFS in ESP-IDF's VFS), here over a temporary directory: whole files,
// streams, renames, directories, listings; a whole-file write that leaves no
// temporary file and replaces the old file in one rename.
#include "harness.h"
#include "../../PosixFileSystem.h"

#include <cstdlib>
#include <string>

using RNS::Bytes;

int main() {
    char root_template[] = "/tmp/rtnode-posixfs-XXXXXX";
    const char* root = mkdtemp(root_template);
    CHECK(root != nullptr, "a temporary directory");
    PosixFileSystem fs(root);

    // Whole files.
    CHECK(!fs.file_exists("/transport_identity"), "nothing there at first");
    Bytes data;
    CHECK(fs.read_file("/transport_identity", data) == 0, "a missing file reads as nothing");
    const Bytes key = host::hex("00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
                                "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
    CHECK(fs.write_file("/transport_identity", key) == 64, "a whole file is written");
    CHECK(fs.file_exists("/transport_identity"), "and is there");
    CHECK(!fs.file_exists("/transport_identity.new"), "with no temporary file left");
    CHECK(fs.read_file("/transport_identity", data) == 64 && data == key, "and reads back");
    CHECK(fs.write_file("/transport_identity", Bytes("short")) == 5, "a rewrite");
    CHECK(fs.read_file("/transport_identity", data) == 5 && data == Bytes("short"), "replaces it whole");
    CHECK(fs.write_file("/empty", Bytes()) == 0 && fs.file_exists("/empty"), "an empty file");
    CHECK(fs.read_file("/empty", data) == 0, "reads as empty");

    // A file in a directory not made yet: the directory is made (as before).
    CHECK(fs.write_file("/cache/0a1b", Bytes("announce")) == 8, "a file in a new directory");
    CHECK(fs.directory_exists("/cache"), "the directory is made for it");

    // Streams.
    {
        RNS::FileStream out = fs.open_file("/destination_table", RNS::FileStream::MODE_WRITE);
        CHECK((bool)out, "a stream for writing");
        out.write((const uint8_t*)"{\"a\":", 5);
        out.write((uint8_t)'1');
        out.close();
        RNS::FileStream more = fs.open_file("/destination_table", RNS::FileStream::MODE_APPEND);
        more.write((uint8_t)'}');
        more.close();
        RNS::FileStream in = fs.open_file("/destination_table", RNS::FileStream::MODE_READ);
        CHECK((bool)in && in.size() == 7 && in.available() == 7, "a stream for reading, its size");
        std::string text;
        CHECK(in.peek() == '{', "peek does not move on");
        for (int c; (c = in.read()) >= 0;) text += (char)c;
        CHECK(text == "{\"a\":1}" && in.available() == 0, "reads what was written and appended");
        CHECK(!fs.open_file("/missing", RNS::FileStream::MODE_READ), "no stream for a missing file");
    }
    {
        // A stream dropped without close() is closed, and written, by its destructor.
        { RNS::FileStream out = fs.open_file("/dropped", RNS::FileStream::MODE_WRITE); out.write((uint8_t)'x'); }
        CHECK(fs.read_file("/dropped", data) == 1, "a dropped stream is written");
    }

    // Renames, removal, listings.
    CHECK(fs.rename_file("/dropped", "/empty") && !fs.file_exists("/dropped"), "a rename over an existing file");
    CHECK(fs.read_file("/empty", data) == 1, "replaces it");
    CHECK(fs.write_file("/cache/2c3d", Bytes("another")) == 7, "a second cache file");
    CHECK(fs.create_directory("/cache/sub") && fs.create_directory("/cache/sub"), "a subdirectory (twice: fine)");
    auto listing = fs.list_directory("/cache");
    CHECK(listing.size() == 2, "a listing holds the files, not the subdirectory");
    CHECK(fs.remove_directory("/cache/sub") && !fs.directory_exists("/cache/sub"), "an empty directory is removed");
    CHECK(fs.remove_file("/cache/0a1b") && !fs.file_exists("/cache/0a1b"), "a file is removed");
    CHECK(!fs.remove_file("/cache/0a1b"), "removing it again fails");
    CHECK(!fs.remove_directory("/cache"), "a directory with files in it stays");

    // Clean up.
    std::string cleanup = std::string("rm -rf ") + root;
    CHECK(std::system(cleanup.c_str()) == 0, "cleaned up");
    return host::report("test_posix_filesystem");
}
