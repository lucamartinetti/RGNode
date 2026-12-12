# Firewall Address Taxonomy

Every packet that reaches the firewall has its addresses extracted, checked against the whitelists (WL#1 + WL#2), and conditionally seeded.

## Two tiers

| Tier | Purpose | Examples |
|------|---------|----------|
| **Tier 1 — seed + check** | User-facing destinations. Added to WL#2 when a LAN packet passes; a backbone packet only refreshes those already known. Checked for `any_known`. | `destination_hash`, `link_id`, queried destination, ratchet hash |
| **Removed** | Useless or harmful. | `getTruncatedHash()` (per-packet content hash, not an identity); `transport_id` (see below) |

A packet's transport id (the relay a `HEADER_2` packet is addressed to) used
to be "tier 2": checked, never seeded. Since no transport id is ever seeded,
it could only match when a sender put a known address there, such as the
hash of a device on the LAN; the packet then passed and its destination was
seeded into WL#2, after which that destination's announces from the backbone
reached the path table and LoRa. A transport id no longer lets a packet
through (`tests/host/test_firewall.cpp`).

---

## By packet type

### ANNOUNCE (`packet_type == 1`)

A node telling the network "I exist, here's how to reach me."

| Field | What it is | Seed? | Check? |
|-------|------------|:-----:|:------:|
| `packet.destination_hash()` | The hash being announced (the destination's identity) | ✅ | ✅ |
| `packet.transport_id()` | Relay transport instance (HEADER_2 only) | ❌ | ❌ |
| Ratchet pubkey hash | `Identity::truncated_hash(packet.data().mid(84,32))` — the destination's ratchet encryption key (only when `context_flag == FLAG_SET` and `data().size() >= 116`) | ✅ | ✅ |

### LINKREQUEST (`packet_type == 2`)

A node asking another node to establish an encrypted link.

| Field | What it is | Seed? | Check? |
|-------|------------|:-----:|:------:|
| `packet.destination_hash()` | The destination being requested | ✅ | ✅ |
| `packet.transport_id()` | Relay transport instance (HEADER_2 only) | ❌ | ❌ |
| `Link::link_id_from_lr_packet(packet)` | Link identifier — needed so the returning LRPROOF can pass the firewall | ✅ | ✅ |

### DATA (`packet_type == 0`)

General-purpose data. Path requests are DATA packets addressed to a control destination.

| Field | What it is | Seed? | Check? |
|-------|------------|:-----:|:------:|
| `packet.destination_hash()` | Where the packet is going | ✅ | ✅ |
| `packet.transport_id()` | Relay transport instance (HEADER_2 only) | ❌ | ❌ |
| Queried destination hash | `packet.data().left(16)` — present only when the DATA packet is a **path request**: `destination_hash` matches a control hash (path.request or tunnel.synthesize) AND `data().size() >= 16`. This is the hash the sender wants to discover a path to. | ✅ | ✅ |

### PROOF (`packet_type == 3`)

Delivery confirmation or link request proof (LRPROOF).

| Field | What it is | Seed? | Check? |
|-------|------------|:-----:|:------:|
| `packet.destination_hash()` | For LRPROOF: the `link_id` from the original LINKREQUEST. For regular proofs: the destination hash. | ✅ | ✅ |
| `packet.transport_id()` | Relay transport instance (HEADER_2 only) | ❌ | ❌ |

A proof from the backbone seeds nothing, and passes only when it answers
this node's traffic: a link id in the link table, a packet hash in the
reverse table, or one of the node's own receipts.

---

## How a path request is identified

A packet is a path request when:
1. It's a **DATA** packet (`packet_type == 0`)
2. Its `destination_hash` matches a **control hash** (`_control_hashes` — contains `path.request` and `tunnel.synthesize`)
3. Its data is at least **16 bytes** (the queried destination hash)

The packet's `destination_hash` is *who processes it* (the path.request endpoint, e.g. `6b9f6601`).  
The packet's first 16 bytes of data are *what it's asking about* (the queried destination, e.g. `0358192f` for Browser).

---

## What is NOT extracted from incoming packets

| Field | Why removed |
|-------|-------------|
| `packet.getTruncatedHash()` | This is a **per-packet content hash** (hash of the packet body), not a node identity. It is unique per packet and can never match any whitelist entry from another source. Extracting it from incoming packets and adding to WL#2 wastes a slot with garbage. |

## What IS whitelisted at forwarding time (not by packet extraction)

When the firewall node forwards a packet from LAN to WAN, the **return path** must be whitelisted so the proof/reply can come back through the firewall.

| Field | When added | Why |
|-------|------------|-----|
| `packet.getTruncatedHash()` | At **forwarding time** (both FWD-TRANSPORT and FWD-LOCAL paths), when creating the `ReverseEntry` for the return route | The returning PROOF packet uses this hash as its `destination_hash`. If it's not in WL#2, the firewall silently drops the proof. |

This is NOT done during the per-packet address extraction loop — it's done at the point where we decide to forward the packet and create a `ReverseEntry`:

```cpp
// At both reverse-entry creation sites:
Bytes th = packet.getTruncatedHash();
_reverse_table.push_back({th, reverse_entry});
// Whitelist so the return proof isn't blocked:
_firewall_mentioned_addresses.push_back(th);
```

---

## Control hash filtering

Addresses matching `_control_hashes` (path.request, tunnel.synthesize) are **never added to WL#2**. These are infrastructure plumbing, not user traffic. Seeding them would allow all backbone path requests to pass — which is how the ~80-path-request flood happened.

---

## Firewall logic summary

```
For every packet:
  1. Extract Tier 1 addresses (seed + check)
  2. any_known = any Tier 1 address is in WL#1 or WL#2,
                 or is a link id in the link table,
                 or is the id of a link that ends at this node
  
  If backbone:
    PROOF answering us (destination in the reverse table, or one of our
      own receipts) → PASS, seed nothing
    any_known == false → BLOCK
    any_known == true  → PASS; the addresses that matched move to the back
                         of their list; nothing new is seeded (the sender
                         chooses the other addresses, and seeding them let
                         the backbone push out what the LAN had asked for)
  
  If local (LoRa, local TCP server, Bluetooth):
    Always PASS, seed Tier 1 addresses into WL#2
```

## Addresses the node mentions itself

The firewall learns what is relevant from LAN-side packets, and the node's
own packets do not pass through it. So nothing the node does for itself is
on a list: a packet from the backbone to one of the node's own destinations
is blocked, and so is the announce of anyone the node itself wants to hear
from.

`Transport::firewall_mention(address)` adds an address to WL#2 as if a
LAN-side packet had named it. It is for a feature of the node that the
operator has turned on and whose addresses the operator has entered, and
for nothing else:

| Who calls it | Addresses | Why |
|---|---|---|
| Telemetry over LXMF ([TELEMETRY.md](TELEMETRY.md)), when it is on | the node's telemetry address | so that a request for telemetry, and a path request for the address, can come in from the backbone |
| | the up to four requesters listed in the setup page | so that their announces come in: they carry the key a request is checked with and the path a reply takes |

The addresses are culled like any other, so the caller mentions them again
every 30 seconds. A requester's announce that comes in is passed on to the
LAN side like any whitelisted announce: on LoRa that is some 200 bytes each
time a requester announces, and it is what gives LoRa-only nodes behind this
one their path to the requester. Control hashes are refused, as from
packets.

## Keeping what is in use

Each whitelist holds 200 addresses and is culled from the front. Every hit
(a check that finds the address, or a seed of one already there) moves the
address to the back, so an address still in use is never the one culled.
Link ids are also known through the link table, which a link enters only
when its request passed this filter and leaves when it goes stale — so a
link keeps working however many new addresses the LAN mentions meanwhile
(`wan-link-survives-churn` in [CONTRACT_TESTS.md](CONTRACT_TESTS.md)).

A link that ends at the node itself, as one to its LXMF address
([LXMF_LINKS.md](LXMF_LINKS.md)), is not in the link table, which holds the
links that pass through. Its id is known for as long as the node keeps the
link: the request passed this filter by naming an address of the node's
own, and the packets after it name only the link
(`tests/host/test_link_gate.cpp`).
