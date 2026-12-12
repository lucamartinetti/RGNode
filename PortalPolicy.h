// ─────────────────────────────────────────────────────────────────────────────
//  PortalPolicy.h — the setup portal's decisions that need no Arduino
//
//  FirewallConfig.h serves the portal; the rules it follows are here so that
//  tests/native/test_portal_policy.cpp can check them on a host.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef PORTAL_POLICY_H
#define PORTAL_POLICY_H

#include <stdint.h>

namespace portal {

// A portal the node opened by itself (after a boot loop) or that the button
// asked for, and that nobody has used for this long, gives way to a normal
// start: a node on a roof must not wait for a visitor that never comes. A
// node with no configuration has nothing to start, so its portal waits.
#ifndef RGNODE_PORTAL_IDLE_MS
#define RGNODE_PORTAL_IDLE_MS (10UL * 60UL * 1000UL)
#endif
static const uint32_t IDLE_MS = RGNODE_PORTAL_IDLE_MS;

// now_ms and last_use_ms are millis() readings (wrap-safe).
inline bool idle_expired(uint32_t now_ms, uint32_t last_use_ms, bool needs_config,
                         uint32_t idle_ms = IDLE_MS) {
    if (needs_config) return false;
    return (uint32_t)(now_ms - last_use_ms) >= idle_ms;
}

// What a save does with a secret (the WiFi password, the IFAC passphrase).
// The page never shows a saved secret, since its access point may be open
// to anyone nearby (PortalAccess.h): an empty field keeps the saved one, a
// new value replaces it, and the "remove" box clears it.
enum class Secret { Keep, Replace, Clear };
inline Secret secret_choice(const char* submitted, bool remove) {
    if (remove) return Secret::Clear;
    if (submitted && *submitted) return Secret::Replace;
    return Secret::Keep;
}

// Appends text to out escaped for the page: safe inside a single- or double-
// quoted attribute value and as element text. A value with a quote in it
// (an SSID like "Joe's WiFi") ended the attribute early, and the next save
// stored what was left. Out is Arduino's String or a std::string.
template <typename Out>
inline void append_escaped(Out& out, const char* text) {
    for (const char* c = text; c && *c; ++c) {
        switch (*c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '\'': out += "&#39;";  break;
            case '"':  out += "&quot;"; break;
            default:   out += *c;
        }
    }
}

}  // namespace portal

#endif
