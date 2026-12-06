// Fuzzes Utilities/Pack.h's reader: what Link.cpp reads from a peer (an RTT,
// a request, a response), on any input.
#include <string>
#include <Utilities/Pack.h>

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const RNS::Bytes in(data, size);
    {
        RNS::Utilities::Pack::Reader r(in);
        double rtt;
        r.number(rtt);
    }
    {
        RNS::Utilities::Pack::Reader r(in);
        size_t count = 0;
        double at;
        RNS::Bytes a, b;
        if (r.array(count) && count <= 3 && r.number(at) && r.bin(a)) r.bin(b);
    }
    {
        // Anything, element after element, until it fails or ends.
        RNS::Utilities::Pack::Reader r(in);
        size_t count = 0;
        double number;
        RNS::Bytes bytes;
        for (int step = 0; step < 64 && r.ok() && !r.at_end(); step++) {
            switch (step % 3) {
            case 0: r.array(count); break;
            case 1: r.number(number); break;
            default: r.bin(bytes); break;
            }
        }
    }
    {
        // A tunnel synthesis extension (RETICULUM_BEHAVIOUR.md §14): a map,
        // its entries read by kind or passed over, nested values included.
        RNS::Utilities::Pack::Reader r(in);
        size_t entries = 0;
        if (r.map(entries)) {
            for (size_t i = 0; i < entries && r.ok(); i++) {
                double key;
                std::string text;
                bool flag;
                if (!r.number(key)) break;
                switch (r.peek()) {
                case RNS::Utilities::Pack::Reader::KIND_STRING: r.str(text); break;
                case RNS::Utilities::Pack::Reader::KIND_FLAG: r.flag(flag); break;
                default: r.skip(); break;
                }
            }
        }
    }
    {
        RNS::Utilities::Pack::Reader r(in);
        while (r.ok() && !r.at_end()) r.skip();
    }
    return 0;
}
