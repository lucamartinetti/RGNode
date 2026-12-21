# Radio neighbours

**A proposal. Nothing here is built yet.**

## What for

To know, for each node this one hears directly over LoRa, how well it is
received and when it was last heard: a signal reading per direct link.

Today a telemetry reply carries the RSSI and SNR of the last LoRa packet,
whoever sent it. On a roof with several neighbours that does not say which
one is heard well, which one has gone quiet, or whether the node hears
anything by radio at all while its backbone is up.

A neighbour here is a node heard over LoRa with nothing in between. A
node reached through another is not one, though the one in between is.

It is the receiving side only. How well a neighbour hears this node is
not something listening can tell, and is not part of this.

The node only listens. It sends nothing to find its neighbours, and
nothing about routing changes.

## What the node would keep

A fixed table of 16 entries in RAM (about 40 bytes each, some 640 bytes),
filled only from packets received on the LoRa interface. Per entry: an
identifier, how it was heard, the last, smoothed, lowest and highest RSSI
and SNR, a sample count, and the ages of the first and last observation.

When the table is full and a new neighbour is heard, an entry not heard for
six hours goes first. Otherwise the entry with the lowest smoothed SNR goes,
and only if the new one's is higher. A neighbour that finds no place is
counted, so a collector can tell the table is too small for the site.

Nothing is written to flash. After a restart the table is empty.

## Who is a neighbour

Only an announce says who sent the frame it came in:

| Heard | The neighbour is | Entered as | Trust |
|---|---|---|---|
| An announce with no transport header and 0 hops | the identity that announces | `announcing` | the hop count is not signed |
| An announce passed on by a transport | the transport id in the header | `relaying` | the transport id is not signed |
| Anything else | nobody: counted as not attributed | | |

Every entry is a node heard directly, one hop away, and the signal is its
own. `announcing` is a node heard sending its own announce. `relaying` is
a node heard passing on somebody else's: the entry is the node that passed
it on, not the one that wrote the announce, which is not in the table at
all.

The identifiers are claims, not proofs. A transport node shows up under
its transport id, as `relaying`, and again under each identity it
announces, as `announcing`: the node cannot tell they are one device. The
table counts identifiers, not devices.

Announces are rare, by design, so a neighbour gives a few samples a day,
not a live reading. That is enough to say who is heard, how well on
average and who has gone quiet. It is not enough to tune an antenna by
watching the numbers move.

Packets from Bluetooth, the local TCP server and a backbone are never
counted, nor are the node's own.

## How it is asked for

The table is sent only in answer to its own request, in one reply: the
eight entries with the highest smoothed SNR, which with a short header fit
the 284 bytes a reply has. No pages.

| Field | Bytes | |
|---|---|---|
| identifier | 16 | whole, never shortened |
| heard | 1 | `announcing` or `relaying` |
| RSSI | 4 | last, smoothed, lowest, highest, in dBm |
| SNR | 4 | last, smoothed, lowest, highest, in quarters of a dB |
| samples | 2 | stops at its largest value |
| age of the last observation | 2 | stops at its largest value |
| age of the first observation | 2 | stops at its largest value |

31 bytes an entry. Names are left out; a collector has them from the
announces it hears.

The request is answered for the requesters already listed for telemetry
and for nobody else, under the same checks and the same one request a
minute.

## Turning it on

Built into the `rgnode_heltec_*` builds and off until turned on in the
setup page, next to telemetry, and only with telemetry on. While off the
node keeps no table at all, so one turned on starts empty. That is one new
stored setting; a node updated from an earlier version has it off.

## What it does not say

That a neighbour hears this node, how many of its packets are lost, or how
far away it is. An announce heard is a reception, one way. A neighbour
that is quiet may simply have sent nothing.

## Open

The four questions in the pull request this file came with.
