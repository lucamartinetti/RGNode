// PortalPolicy.h: when an unused setup portal gives way to a normal start.
#include "../../PortalPolicy.h"
#include <cstdio>
#include <string>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

int main() {
    using portal::idle_expired;
    const uint32_t idle = portal::IDLE_MS;
    check(idle == 10UL * 60UL * 1000UL, "ten minutes by default");

    check(!idle_expired(1000, 1000, false), "just used: stays");
    check(!idle_expired(1000 + idle - 1, 1000, false), "a moment short of the limit: stays");
    check(idle_expired(1000 + idle, 1000, false), "unused for the limit: gives way");
    check(!idle_expired(1000 + 10 * idle, 1000, true), "no configuration: waits however long");

    // millis() wraps after 49.7 days of uptime.
    const uint32_t before_wrap = 0xFFFFFFFFu - 1000;
    check(!idle_expired(before_wrap + 2000, before_wrap, false), "across the wrap, recent use: stays");
    check(idle_expired(before_wrap + idle, before_wrap, false), "across the wrap, unused: gives way");

    check(idle_expired(500, 0, false, 500), "a shorter limit can be given");

    // Secrets the page never shows.
    using portal::Secret;
    check(portal::secret_choice("", false) == Secret::Keep, "empty field keeps the saved secret");
    check(portal::secret_choice(nullptr, false) == Secret::Keep, "missing field keeps it");
    check(portal::secret_choice("new", false) == Secret::Replace, "a value replaces it");
    check(portal::secret_choice("", true) == Secret::Clear, "the remove box clears it");
    check(portal::secret_choice("new", true) == Secret::Clear, "the remove box wins over a typed value");

    // Values written into the page.
    auto escaped = [](const char* text) { std::string out; portal::append_escaped(out, text); return out; };
    check(escaped("Joe's WiFi") == "Joe&#39;s WiFi", "a quote does not end the attribute");
    check(escaped("a\"b") == "a&quot;b", "double quote");
    check(escaped("<script>&") == "&lt;script&gt;&amp;", "markup and ampersands");
    check(escaped("plain-name_1") == "plain-name_1", "plain text unchanged");
    check(escaped("") == "" && escaped(nullptr) == "", "empty and null");
    check(escaped("p\xc3\xa4ss") == "p\xc3\xa4ss", "UTF-8 passes through");

    std::printf("test_portal_policy: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
