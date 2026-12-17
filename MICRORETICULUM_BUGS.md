# microReticulum Bug Report

## 1. Copy-vs-Reference Bugs in Transport.cpp

### Summary

Several locations in `Transport.cpp` retrieve `LinkEntry` or `DestinationEntry` values from `std::map` containers **by copy** instead of **by reference**. Subsequent mutations (setting `_validated`, updating `_timestamp`) only affect the local copy — the actual map entry is never updated.

This is a Python→C++ porting issue: in Python, `dict[key]` returns a reference to the value, so `transport.link_table[link_id][0] = time.time()` mutates the dict entry in place. In C++, `(*iter).second` returns a copy when assigned to a non-reference variable.

### Bug 1a — LRPROOF handler: `_validated` never set on map entry (CRITICAL)

**File:** `Transport.cpp`, LRPROOF handling section  
**Code (before fix):**
```cpp
LinkEntry link_entry = (*_link_table.find(packet.destination_hash())).second;  // COPY
// ... later:
link_entry._validated = true;  // Only updates local copy
```

**Impact:** The link_table entry's `_validated` stays `false`. The culling code in `jobs()` checks:
```cpp
if (link_entry._validated) {
    if (OS::time() > (link_entry._timestamp + LINK_TIMEOUT)) { ... }  // 15 minutes
} else {
    if (OS::time() > link_entry._proof_timeout) { ... }               // 6-18 seconds
}
```
Since `_validated` is never set to `true`, the entry is culled at `proof_timeout` (6 × hops = **6–18 seconds**) instead of `LINK_TIMEOUT` (15 minutes). All subsequent link data packets (resource chunks, keepalives, etc.) are silently dropped once the entry is removed.

**Symptom:** Resource transfers start successfully but fail after a few seconds. Link establishes, some data transfers, then all traffic stops. Affects both directions.

**Fix:** Change to reference:
```cpp
LinkEntry& link_entry = (*_link_table.find(packet.destination_hash())).second;
```

### Bug 1b — Link transport handler: `_timestamp` never refreshed (CRITICAL)

**File:** `Transport.cpp`, link transport handling section  
**Code (before fix):**
```cpp
LinkEntry link_entry = (*link_iter).second;  // COPY
// ... later:
link_entry._timestamp = OS::time();  // Only updates local copy
```

**Impact:** Even with Bug 1a fixed, the link_table entry's `_timestamp` is set once (at LINKREQUEST time) and never refreshed during ongoing link data forwarding. For long-running transfers exceeding `LINK_TIMEOUT` (KEEPALIVE=360s, STALE_TIME=720s, LINK_TIMEOUT=900s = 15 minutes), the entry is eventually culled and the transfer fails.

**Fix:** Change to reference:
```cpp
LinkEntry& link_entry = (*link_iter).second;
```

### Bug 1c — Standard inbound transport forwarding: `_timestamp` never refreshed

**File:** `Transport.cpp`, inbound transport forwarding (HEADER_2 packets where we are the designated next-hop)  
**Code (before fix):**
```cpp
DestinationEntry destination_entry = (*destination_iter).second;  // COPY
// ... later:
destination_entry._timestamp = OS::time();  // Only updates local copy
```

**Impact:** Path timestamps are never refreshed when packets are actively being forwarded along that path. Paths could be culled while still in active use, though the timeout is typically long enough (DESTINATION_TIMEOUT) that this is less likely to cause issues than the link_table bugs.

**Fix:** Change to reference:
```cpp
DestinationEntry& destination_entry = (*destination_iter).second;
```

### Bug 1d — Outbound transport forwarding: `_timestamp` never refreshed

**File:** `Transport.cpp`, `outbound()` method  
**Code (before fix):**
```cpp
DestinationEntry destination_entry = (*_destination_table.find(packet.destination_hash())).second;  // COPY
// ... later:
destination_entry._timestamp = OS::time();  // Only updates local copy
```

**Impact:** Same as 1c — outbound path forwarding never refreshes the path timestamp.

**Fix:** Change to reference:
```cpp
DestinationEntry& destination_entry = (*_destination_table.find(packet.destination_hash())).second;
```

### How to audit for more

Search for the pattern: assignments from map iterators without `&`:
```
grep -n "Entry [a-z_]* = " Transport.cpp
```
Any line matching `SomeEntry variable_name = (*iter).second;` (without `&` after the type) that later mutates a field of `variable_name` is a bug.

---

## 2. Potential additional copy-vs-reference instances (non-mutating — safe but wasteful)

The following locations also copy entries but only read from them (no mutation). They are not bugs but are unnecessarily copying large structs:

- `for_local_client` check: `LinkEntry link_entry = (*link_iter).second;` — read-only, safe
- `for_local_client` check: `DestinationEntry destination_entry = (*destination_iter).second;` — read-only, safe
- `proof_for_local_client` check: `ReverseEntry reverse_entry = (*reverse_iter).second;` — read-only, safe
- Several `DestinationEntry` copies in `has_path()`, `hops_to()`, `next_hop()`, `next_hop_interface()` — read-only, safe

These could be changed to `const auto&` for efficiency but are not correctness bugs.

---

## 3. `std::map::insert()` silently fails on existing keys

### Summary

In Python, `dict[key] = value` always overwrites. In C++, `std::map::insert({key, value})` is a **no-op** if the key already exists — it silently discards the new value and returns the old entry.

### Bug 3a — `_destination_table` path updates silently ignored

**File:** `Transport.cpp`, path table update code  
**Code (before fix):**
```cpp
_destination_table.insert({destination_hash, new_destination_entry});
// If destination_hash already exists, the insert does NOTHING.
// The old (stale) path entry remains.
```

**Impact:** When a destination announces a new path (e.g. it roamed to a different transport node), the path table keeps the old stale entry. Packets continue to be routed to the old path, which may no longer work.

**Fix:** Erase before insert:
```cpp
_destination_table.erase(destination_hash);
_destination_table.insert({destination_hash, new_destination_entry});
```

**Note:** This same pattern (`insert` without `erase`) should be audited across ALL map insertions in the codebase. Any map that might receive updated entries for existing keys needs the erase-before-insert pattern, or should use `operator[]` or `insert_or_assign()`.

---

## 4. Memory Leaks — Unbounded Data Structures

### Bug 4a — `_firewall_local_addresses`: no cap, no eviction (HIGH RISK)

**File:** `Transport.cpp`

The `_firewall_local_addresses` set accumulates every local device address seen via LoRa announces. There is no size cap and no eviction mechanism. On a long-running RTNode that sees many transient devices, this grows without bound.

**Impact:** Slow heap exhaustion over days/weeks of operation. Particularly problematic on ESP32 with limited RAM.

**Fix needed:** Add a size cap (e.g. 200) with timestamp-based or LRU eviction, similar to how `_firewall_mentioned_addresses` is capped.

### Bug 4b — `_held_announces`: no cap, can orphan

**File:** `Transport.cpp`

The `_held_announces` map stores announces waiting to be retransmitted. There is no size cap. If the retransmit never triggers (e.g. the outbound interface disappears), entries can be orphaned and accumulate indefinitely.

**Impact:** Slow memory leak, exacerbated on busy networks with many announces.

**Fix needed:** Add a size cap or timeout-based eviction.

### Bug 4c — `_pending_local_path_requests`: entries never erased

**File:** `Transport.cpp`  
**Status:** Fixed (added `.erase(iter)` call)

Entries in `_pending_local_path_requests` were inserted but never removed after the path request was fulfilled. Over time the map grew without bound.

### Bug 4d — `_path_requests`: entries never culled

**File:** `Transport.cpp`  
**Status:** Fixed (added `DESTINATION_TIMEOUT`-based culling in `jobs()`)

The `_path_requests` map recorded timestamps of path requests but entries were never removed. Each unique destination hash that triggered a path request stayed in the map forever.

---

## 5. Spurious Path Request Broadcasts

### Bug 5a — Firewall Path A sends PATH REQUEST for every link data packet

**File:** `Transport.cpp`, firewall mode local→backbone forwarding  
**Code (before fix):**
```cpp
// Firewall Path A: local device packet, no path in _destination_table
else {
    DEBUG("FIREWALL: No path to " + packet.destination_hash().toHex() + " for local packet. Requesting path.");
    request_path(packet.destination_hash());
}
```

**Impact:** Link data packets are addressed to a `link_id` (the link's unique identifier), not a destination hash. The `link_id` will never be found in `_destination_table` — it's only in `_link_table`. So **every** link data packet from a local device triggers a `request_path(link_id)` call, which broadcasts a PATH REQUEST for a hash that is not any destination.

For a resource transfer with 100 chunks, this sends 100 useless PATH REQUEST broadcasts over LoRa (with no deduplication — `request_path()` always sends). This wastes radio airtime and can cause congestion-related timeouts on slow LoRa links.

**Fix:** Check if the destination is a known link_id before requesting a path:
```cpp
else {
    if (_link_table.find(packet.destination_hash()) == _link_table.end()) {
        DEBUG("FIREWALL: No path to " + packet.destination_hash().toHex() + " for local packet. Requesting path.");
        request_path(packet.destination_hash());
    }
}
```

### Bug 5b — Same issue in standard transport HEADER_2 fallback path

**File:** `Transport.cpp`, inbound transport forwarding (where we are designated next-hop but destination_table lookup fails)

Same pattern: for link data packets with HEADER_2/TRANSPORT headers where the transport_id matches us, if the destination_hash (which is a link_id) isn't in the destination table, the code requests a path for the link_id — another spurious broadcast.

**Fix:** Same guard — check `_link_table` before calling `request_path()`.

---

## 6. General Audit Recommendations

### 6a — Systematic `insert()` audit

Every `std::map::insert()` call in the codebase should be reviewed. The ones that are intentional "insert-if-not-exists" semantics are fine. The ones ported from Python `dict[key] = value` (which overwrites) need to use erase+insert or `insert_or_assign()`.

### 6b — Systematic copy-vs-reference audit

Run:
```bash
grep -n "Entry [a-z_]* = .*\.second" Transport.cpp
```
Any match where the variable is later mutated (assigned to `._timestamp`, `._validated`, etc.) is a bug.

### 6c — Data structure caps

Every `std::map` and `std::set` in Transport that accumulates entries over time needs:
1. A size cap appropriate for ESP32 memory constraints
2. An eviction strategy (timestamp-based, LRU, or lexicographic)
3. Culling in the `jobs()` periodic task

---

## 7. Packet Hashlist Timing Bug — Link Transport Breakage on Shared Media

### Bug 7a — Premature packet hash insertion breaks link transport (FIXED)

**File:** `Transport.cpp`, inbound() after packet_filter

**Bug:** The C++ code unconditionally added every accepted packet's hash to
`_packet_hashlist` immediately (line ~1505), before link transport or proof
handling ran:
```cpp
_packet_hashlist.insert(packet.packet_hash());  // Always, immediately
```

The Python reference implementation (`Transport.py` lines 1362-1373)
**defers** insertion for two cases:
1. Packets whose `destination_hash` is in `link_table` (link data packets)
2. LRPROOF packets (type=PROOF, context=LRPROOF)

For link data: the hash is added later, **inside** the link transport
forwarding block, only after a valid outbound direction is confirmed
(`Transport.py` line 1544).

For LRPROOF: the hash is **never** added (allowing duplicate proofs to be
processed on multiple interfaces).

**Impact:** On shared-medium interfaces (e.g. LoRa), a packet belonging to a
link that transports through this node may arrive on the "wrong" interface
first (e.g. received on LoRa before it arrives via TCP backbone). The
premature hash insertion causes the correct arrival to be filtered as a
duplicate for non-resource contexts (DATA ctx=0, LINKIDENTIFY, LRRTT,
LINKCLOSE). Resource contexts (RESOURCE, RESOURCE_REQ, RESOURCE_PRF)
are unaffected because they bypass the hashlist check in `packet_filter`.

**Fix:** Defer hash insertion for link-table and LRPROOF packets, matching
the Python reference implementation. Add `_packet_hashlist.insert()` inside
the link transport forwarding block after direction is confirmed.

*2026-10-25:* the rule is now described in
[RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §3 and the code rewritten from
that description, since RTNode (GPL-3) cannot carry code translated from the
Python implementation (Reticulum License).

---

## 8. Missing Link MTU Clamping — 70% Resource Transfer Stall (CRITICAL)

### Summary

**Status:** FIXED (v1.0.12, 2026-02-28)

`Transport.cpp` did not clamp the link MTU when forwarding `LINKREQUEST` packets through the transport node. The Python reference implementation (`Transport.py` lines 1458–1480) performs this clamping to ensure the negotiated link MTU does not exceed the capacity of any intermediate hop's interface.

*2026-10-25:* the v1.0.12 fix followed the Python code. It is now one function,
`fit_link_request_mtu()`, written from the description in
[RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §6, since RTNode (GPL-3) cannot
carry code translated from the Python implementation (Reticulum License).

### Bug 8a — LINKREQUEST forwarded without MTU clamping

**File:** `Transport.cpp`, all three LINKREQUEST forwarding paths:
1. Standard transport forwarding (next-hop routing, ~line 1729)
2. Firewall mode: local → backbone (~line 1875)
3. Firewall mode: backbone → local (~line 1959)

**Code (before fix):**
```cpp
if (packet.packet_type() == Type::Packet::LINKREQUEST) {
    // ... creates link_entry, inserts into _link_table ...
    // MTU signalling bytes in new_raw are forwarded UNCHANGED
}
```

What a relaying node must do instead is described in
[RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §6.

**Impact:** When both endpoints connect via TCP (HW_MTU=8192) through a V3 RTNode (HW_MTU=1064):

1. Sender's `LINKREQUEST` signals 8192-byte link MTU.
2. V3 forwards the request **unchanged** to the receiver.
3. Receiver confirms 8192-byte MTU → resource segments sized at ~7500 bytes (6 parts for a 46 KB file).
4. V3's HDLC deframer buffer (`rxbuf[1064]`) **silently truncates** oversized segments.
5. Only 4 of 6 truncated segments partially survive → receiver times out waiting for remaining parts → permanent stall at ~70%.

**Symptom:** LXMF resource transfers through the V3 RTNode stall permanently at ~70% progress. The sender keeps retrying but never completes.

### Bug 8b — `TcpInterface` does not declare `FIXED_MTU`

**File:** `TcpInterface.h`, constructor

**Code (before fix):**
```cpp
_HW_MTU = TCP_IF_HW_MTU;  // 1064
// _FIXED_MTU defaults to false
```

**Impact:** Even if Transport had MTU clamping code, it would skip clamping for this interface because `FIXED_MTU()` returns `false`. The interface's `HW_MTU` value is not treated as authoritative.

### Bug 8c — HDLC deframer silently truncates oversized frames

**File:** `TcpInterface.h`, `_hdlc_deframe()`

**Code (before fix):**
```cpp
if (c.rxlen < TCP_IF_HW_MTU) {
    c.rxbuf[c.rxlen++] = byte;
}
// Else: byte silently discarded, truncated frame delivered as if complete
```

**Impact:** When a client sends a frame larger than `TCP_IF_HW_MTU` (1064 bytes), the deframer silently drops bytes beyond the buffer limit and delivers the truncated frame to Transport as if it were complete. This corrupts resource data segments and hashmap updates, causing the resource transfer protocol to stall.

### Diagnosis

**Serial log evidence (pre-fix):**
- `LINK-XPORT: FWD` entries show 5 `RESOURCE_DAT` (ctx=1) segments forwarded, each silently truncated to 1064 bytes (from ~7500).
- After the 5th segment, no more `LINK-XPORT` entries — the receiver's `RESOURCE_HMU` (hashmap update, ctx=4) response is also truncated/corrupted and never processed.
- Receiver log: `"Timed out waiting for 4 parts, requesting retry"` — retry also stalls.

**Sender log evidence (pre-fix):**
```
Signalling link MTU of 8.19 KB for link
Destination confirmed link MTU of 8.19 KB    ← should have been clamped to 1064
The transfer of <LXMessage ...> is in progress (70.0%)   ← stuck forever
```

### Fix

#### 8a — MTU clamping in `Transport.cpp` (3 locations)

Added MTU clamping logic to all three `LINKREQUEST` forwarding paths. When the path MTU in the link request exceeds `min(prev-hop HW_MTU, next-hop HW_MTU)`, the signalling bytes are rewritten using `Link::signalling_bytes()`. If the outbound interface has no MTU or doesn't support MTU configuration, the signalling bytes are stripped entirely.

```cpp
uint16_t path_mtu = Link::mtu_from_lr_packet(packet);
if (path_mtu > 0) {
    uint16_t ph_mtu = packet.receiving_interface().HW_MTU();
    uint16_t nh_mtu = outbound_interface.HW_MTU();
    if (nh_mtu == 0) {
        new_raw = new_raw.left(new_raw.size() - Type::Link::LINK_MTU_SIZE);
    } else if (!outbound_interface.AUTOCONFIGURE_MTU() && !outbound_interface.FIXED_MTU()) {
        new_raw = new_raw.left(new_raw.size() - Type::Link::LINK_MTU_SIZE);
    } else if (nh_mtu < path_mtu || (ph_mtu > 0 && ph_mtu < path_mtu)) {
        uint16_t clamped = std::min(nh_mtu, (ph_mtu > 0) ? ph_mtu : nh_mtu);
        auto mode = Link::mode_from_lr_packet(packet);
        Bytes clamped_mtu_bytes = Link::signalling_bytes(clamped, mode);
        new_raw = new_raw.left(new_raw.size() - Type::Link::LINK_MTU_SIZE) + clamped_mtu_bytes;
    }
}
```

#### 8b — `FIXED_MTU` in `TcpInterface.h`

Set `_FIXED_MTU = true` in the constructor so Transport uses the interface's `HW_MTU` (1064) for clamping decisions.

#### 8c — Truncation detection in `TcpInterface.h`

Added a `truncated` flag to `TcpClient`. Frames exceeding `TCP_IF_HW_MTU` are now **dropped with a diagnostic log** instead of silently truncated:

```
[TcpIF] DROPPED oversized frame from client 1 (>1064 bytes, buffered 1064)
```

### Verification

**Sender log (post-fix):**
```
Signalling link MTU of 8.19 KB for link
Destination confirmed link MTU of 1.06 KB    ← clamped!
*** DELIVERY RESULT: DELIVERED (state=8) elapsed=2.8s ***
```

**V3 serial log (post-fix):**
```
MTU CLAMP: path=8192 ph=1064 nh=1064 -> clamped=1064
```

**File integrity:** SHA-256 of received `test.pdf` matches original (`9bcb7b21d2bc7bbf...`).

### Test Reproduction

```bash
cd test-harnesses/RTNode-HeltecV4
bash run_test.sh
```

Sends `test.pdf` (46.1 KB) as an LXMF attachment through the V3 RTNode. Pre-fix: stalls at 70%. Post-fix: delivers in ~3 seconds.

## 9. Announce Size and Damaged Files Read at Boot (FIXED)

Found by comparing the node with Reticulum 1.6.1 on generated announces, and
by fuzzing the files a node reads back at boot (`tests/fuzz/fuzz_persist.cpp`).

### Bug 9a — Announce size limits not enforced; the largest legal announce cut by a byte

Reticulum 1.6.1 drops an announce frame over the MTU (500 bytes), and a
header-1 announce that leaves no room for the 16-byte transport id a
transport node adds (over 484 bytes), as protocol violations
(`Transport.inbound`). `Transport::inbound()` had neither check. Passing an
announce on, the node builds a header-2 packet with `Packet`'s constructor,
which held every packet's data to the MDU (464 bytes) and set `_truncated`:
a 484-byte announce went out as 499 bytes with a signature that no longer
verified. **Fix:** both checks in `inbound()` after the hop count is raised;
an announce's data may fill the MTU in the constructor (the MDU allows for
encryption, which announces do not have). Test: `test_announce_size`.

### Bug 9b — Path table key read without its end

`Persistence::deserialize(std::map<Bytes, T>&, ...)` read each key with
`readBytesUntil('"', key_str, sizeof(key_str))` into `char key_str[33]`.
`readBytesUntil` does not end the string: a key of 33 characters or more
filled the buffer and `assignHex()` ran `strlen()` past it (stack
out-of-bounds read); a shorter key kept the tail of the one before it, so a
path came back under another destination. **Fix:** room for one character
more than a hash and the end, the string ended after the read, and an
entry whose key is not exactly a hash's length skipped (its value is still
read, to stay in step). Test: `test_persist_damaged`.

### Bug 9c — Cached announce parsed without its length

`Persistence::deserialize(T&, ...)`, which `Transport::get_cached_packet()`
uses, passed `_buffer.data()` to `deserializeJson()` without a length. The
buffer has no terminating zero, so a file cut inside a string (a power cut
while it is written; files are written in place) was read past its end:
into what an earlier, longer file left in the buffer, or past the
allocation when the buffer held just this file (after an empty file was
read). **Fix:** the length is passed (also to `deserializeMsgPack()`). Test:
`test_persist_damaged`.

### Bug 9e — Emission time read from a cut cached announce

`Transport::announce_emitted()` read the 5 bytes of the emission time
inside the random blob without checking that the packet's data holds them.
Inbound announces are checked whole before it is called; cached announces
read back at boot (`read_path_table()`, which takes each restored route's
emission time from its announce) are not, and one cut short was read past
its end. **Fix:** the blob must be whole, and a restored route whose
cached announce is not a whole announce is dropped like one whose announce
is missing. Test: `test_persist_damaged`; fuzz input
`regressions/persist/d4-short-announce`.

### Bug 9d — A second's wait at the end of every path table read

`Stream::timedRead()` waits up to the stream's timeout (1 s by default) for
the next byte. `Persistence::deserialize()` ends a path table read with a
`find(',')` that runs to the end of the file, so every read of the table
took a second more. **Fix:** a `FileStream` has a timeout of 0: a file does
not grow while it is read.


## 10. Ported from Upstream microReticulum (FIXED)

RGNode's stack is a copy of upstream
[microReticulum](https://github.com/attermann/microReticulum) 0.2.4
(3c4978f), changed since. Upstream's commits up to 5dd9af9 (2026-11-10)
were checked against the node's code and against Reticulum 1.6.2; the
fixes below were ported, each credited to its upstream commit and author
(microReticulum is Apache-2.0). Upstream changes that diverge from
Reticulum (neighbour probing, filtering unresponsive paths), and those for
features the node does not use (provisioning, remote management,
microStore, resources), were not.

Several of these are in code for links that end at the node. None of the
firmware's own destinations takes links today; they are the library's
part, for when one does.

### Bug 10a — `Bytes::mid()` and odd hex digits read past the buffer

*Upstream b2dc394, Dan Beard.* `mid(begin, len)` cut `len` to what is there
only when `begin + len` did not wrap; with a `len` near `SIZE_MAX` the copy
read past the buffer. `assignHex()` and `appendHex()` read the last of an
odd number of digits with the byte after the string. **Fix:** `len` is
compared with what remains; an odd last digit is left out. Test:
`test_bytes`.

### Bug 10b — Concluded receipts never left the list

*Upstream b2dc394, Dan Beard; equality from 27a7868, Chad Attermann.* Both
receipt culls (timed out in `jobs()`, proved in `inbound()`) removed the
receipts list's entries from the list to cull, not the other way round.
Every receipt stayed until the 20-entry cap pushed it out, failing a
receipt still waiting once 20 more packets had been sent. Swapping the loop
alone would have removed every receipt: `PacketReceipt` had no
`operator==`, so `==` went through `operator bool`. **Fix:** the loops
swapped, and `operator==` compares the shared object. Test:
`test_receipts`.

### Bug 10c — Path request tags culled in set order

*Upstream ae5b221, Chad Attermann; found by @nilu96.* `_discovery_pr_tags`
is a `std::set`; the cull erased from its beginning, the lowest tags, not
the oldest, so a request just answered could be answered again when a
neighbour passed it back. (Upstream's commit also fixed the packet
hashlist; the node's is a vector culled oldest first already.) **Fix:** as
Reticulum's `discovery_pr_tags` and `discovery_pr_tags_prev`: a full set
becomes the previous one, and a tag in either is a copy. Test:
`test_pr_tags`.

### Bug 10d — Timers from 0.2.4

*Upstream 49ccbc2 and c6ad560, Chad Attermann.* Upstream moved its timers
towards Reticulum's. Set here to Reticulum 1.6.2's values (from its
`Transport.py` and `Link.py`): `REVERSE_TIMEOUT` 3 minutes (was 30),
`PATH_REQUEST_MI` 20 s (5), `PATH_REQUEST_GRACE` 0.4 s (0.35), the link's
`STALE_GRACE` 5 s (2), and the new `PATH_REQUEST_GATE_TIMEOUT` 45 s for
how long a path request the node made is remembered (the cull used twice
`PATH_REQUEST_MI`, 10 s: a slower answer from beyond the distance limit,
RETICULUM_BEHAVIOUR.md §10, was refused). Test: `test_timers`.

### Bug 10e — Link MTU not held to the interface, not confirmed in the proof

*Upstream 5864a3c, O11v3r; c6ad560, Chad Attermann.* Reticulum holds the
MTU a link request for a local destination asks for to what the receiving
interface carries (`Transport.inbound`), and `Link.prove()` signs and sends
three signalling bytes confirming it. The node took the MTU as asked and
proved without them; the peer then took 500 bytes. **Fix:** both, as
Reticulum. Test: `test_link_mtu`.

### Bug 10f — A link's packets went out on every interface

*Upstream 3153a00, Chad Attermann.* A link that ends at the node has no
path, so its packets (the proof first) took the broadcast branch of
`Transport::outbound()`, where the check for the link's interface was
commented out. **Fix:** only the link's attached interface, as Reticulum.
Test: `test_link_interface`.

### Bug 10g — A link's packet over another interface kept its hash

*Upstream c6ad560, Chad Attermann.* Reticulum takes the hash of a link
packet that came over an interface not the link's back out of the packet
filter, so the same packet is still taken over the link's own. The node
kept it, and dropped the packet when it came the right way. **Fix:** as
Reticulum. Test: `test_link_interface`.

### Bug 10h — A link's RTT packet fell through to LINKCLOSE; teardown ran twice

*Upstream e3a128e, O11v3r; 2d07d9b, Jamie Counsell.* The `LRRTT` case in
`Link::receive()` had no `break`, so the RTT packet was also read as a
close request, and one whose plaintext was the link id closed the link.
`Link::teardown()` on a closed link ran `link_closed()` and the closed
callback again. **Fix:** the `break`, and `teardown()` returns on a closed
link, as Reticulum's. Test: `test_link_close`.

### Bug 10i — Proofs of packets sent over a link never taken; any signature valid

*Upstream db5793d, Jamie Counsell; 69f94e3, Chad Attermann.*
`PacketReceipt::validate_link_proof()` had its check stubbed to `false`,
so such a packet's receipt always timed out. Behind the stub,
`Link::validate()` ignored what `verify()` answered (Python's raises,
libsodium's returns) and took any signature. **Fix:** both, as Reticulum;
a proof also sets the link's `last_proof`. Test: `test_link_proof`.

## 11. A Receipt's Timeout Callback Never Called (FIXED)

Found adding telemetry's count of unacknowledged answers (TELEMETRY.md).

### Bug 11a — `PacketReceipt::check_timeout()` set the status and stopped

When a receipt runs out of time Reticulum sets it to `FAILED` (or `CULLED`)
and calls its timeout callback (`PacketReceipt.check_timeout`). The node's
`check_timeout()` set the status, and the branch that should call the
callback was empty: `set_timeout_callback()` took one that never ran.
Nothing in the firmware set one until now. **Fix:** called as Reticulum
calls it, in the jobs pass that finds the receipt timed out (Reticulum
starts a thread for it), with an exception logged as the delivery callback's
is. Test: `test_reply_route`.
