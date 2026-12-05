// The airtime limit for traffic passing through (TransitCap.h).
#include "../../TransitCap.h"

#include <cmath>
#include <cstdio>
#include <string>

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { ++failures; std::printf("FAIL: %s\n", what.c_str()); }
}
static bool near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

int main() {
    using namespace transit_cap;

    // The setting.
    check(near(limit_from_byte(0xFF), 0.10f), "a byte never written is the default, 10%");
    check(near(limit_from_byte(0), 0.0f), "0 is off");
    check(near(limit_from_byte(90), 0.09f), "90 is 9.0%");
    check(near(limit_from_byte(5), 0.005f), "5 is 0.5%");
    check(near(limit_from_byte(254), 0.25f), "past 25% is 25%");
    check(byte_from_percent(9.0f) == 90, "9% is stored as 90");
    check(byte_from_percent(0.05f) == 1, "0.05% rounds to 0.1%");
    check(byte_from_percent(0.0f) == 0 && byte_from_percent(-3.0f) == 0, "0 or less is off");
    check(byte_from_percent(NAN) == 0, "not a number is off");
    check(byte_from_percent(40.0f) == MAX_TENTHS, "past 25% is 25%");
    for (int b = 0; b <= MAX_TENTHS; b++) {
        if (byte_from_percent(limit_from_byte((uint8_t)b) * 100.0f) != b) { check(false, "byte " + std::to_string(b) + " round-trips"); break; }
    }

    // The decision.
    check(!shut(0.09f, 0.0899f), "below the limit: open");
    check(shut(0.09f, 0.09f), "at the limit: shut");
    check(!shut(0.0f, 0.5f), "off: never shut");

    // The gate: it shuts once, holds, and opens again.
    Gate gate;
    Gate::Change change;
    check(gate.pass(0.09f, 0.05f, change) && change == Gate::NONE, "open, and it was");
    check(!gate.pass(0.09f, 0.091f, change) && change == Gate::SHUT, "shuts at the limit, and holds the frame");
    check(!gate.pass(0.09f, 0.095f, change) && change == Gate::NONE, "stays shut");
    check(gate.held == 2 && gate.held_while_shut == 2, "two frames held");
    check(gate.pass(0.09f, 0.08f, change) && change == Gate::OPENED, "opens below the limit");
    check(!gate.pass(0.09f, 0.10f, change) && change == Gate::SHUT && gate.held_while_shut == 1 && gate.held == 3,
          "shut again: counted afresh, and in all");
    check(gate.pass(0.0f, 0.5f, change) && change == Gate::OPENED, "turned off: open");

    std::printf("test_transit_cap: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
