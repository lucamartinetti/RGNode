# Telemetry and updates over a link

The node's LXMF address takes messages over a Reticulum link, as LXMF's
direct delivery sends them, and answers on the link. A node asked that way
needs no route to whoever asks, and need not have heard their announce.
Messages in a packet of their own are taken as before, so collectors and
updaters from before this still work, and the new ones still reach nodes
that take no links.

*Code: `LxmfEndpoint.h` ("Links", "Answering on a link"),
`TelemetryResponder.h`, `FirmwareUpdateResponder.h`;
`Destination::set_link_requested_callback()` and the firewall's rule for a
link of the node's own in `lib/microReticulum`; `tools/rgnode_telemetry.py`
and `tools/rgnode_update.py` (`--delivery`). The formats are LXMF's and
Reticulum's; nothing here is a format of RGNode's own.*

## Why

A telemetry request or an update message goes to the node in one packet.
The node acknowledges it with a proof, and answers with a message of its
own.

- **The proof** needs no route. Every node the request passed remembers for
  a few minutes where it came from, and the proof goes back along that
  trail.
- **The answer** is a new packet, addressed to whoever asked. The node, and
  every node on the way, must hold a route to them, and those routes come
  only from the asker's announces, which have to spread across the whole
  network the other way.

Far from its collector the two come apart. A node on a roof, six hops from
its collector across a public network, acknowledged four requests of five,
three of them within two seconds, and answered none
([TELEMETRY.md](TELEMETRY.md), `rgnode_telemetry_confirmed_total`). An
update of that node had failed the same way: its messages were
acknowledged, and no status came back.

Reticulum's answer to that is the link. A link request travels the route to
the node like any packet, and every node it passes keeps an entry for the
link. Everything sent on the link afterwards, in either direction, follows
those entries. LXMF uses links for its direct delivery, and sends answers
back over the link a message came on.

## The exchange

One telemetry request over a link, as `rgnode_telemetry.py` sends it:

| | Frame | From | Bytes |
|---|---|---|---|
| 1 | link request | collector | 86 |
| 2 | link proof | node | 118 |
| 3 | round-trip time, which brings the link up at the node | collector | 83 |
| 4 | identification: the collector's public key, and its signature over the link's id | collector | 211 |
| 5 | the request, an LXMF message | collector | 195 |
| 6 | proof of the request | node | 115 |
| 7 | the reply, an LXMF message | node | 275 |
| 8 | proof of the reply | collector | 115 |
| 9 | link close | collector | 99 |

The same request in packets is four frames: request (211), proof (115),
reply (291), proof (115). The bytes are those of the last hop, for a reply
of 19 values, worked out from the formats and not measured on the air.

So a request over a link is nine frames and about 1300 bytes where one in
packets is four frames and about 730: at SF8 and 250 kHz, 2.1 seconds on
the air where it was 1.15. The node itself sends three frames where it
sent two, 0.82 seconds where it was 0.65: a quarter more. The rest of the
difference is sent towards the node, by the neighbour it hears.

An update keeps one link for the whole run. Frames 1 to 4 and 9 are paid
once, and every message after that is 16 bytes shorter than in a packet of
its own.

## What the node does

**Link requests.** A link request is answered with a proof before the node
can know who asks: a key agreement, a signature, and 118 bytes on the air.
So the node answers few of them: four at once, then one a minute. It keeps
three links at once, those still being set up among them. When a fourth is
asked for, one goes: a link that has not come up 30 seconds after it was
asked for first, then one of somebody known that has been quiet for a
minute or more. A link that is being set up, and one that is up and has
not yet said whose it is, keep their place for the 30 seconds each of them
has: a listed peer's link is in both states on its way, and whoever sends
three link requests would otherwise have it closed before it could ask
anything. If none can go, the request is not answered. A request not
answered is counted, and one in sixteen logged.

**Who is at the other end.** Reticulum lets the initiator of a link show
which identity is its own: it sends its public key and a signature over the
link's id (`LINKIDENTIFY`). LXMF does that on every link it sends over. The
node takes the identity for an LXMF address, and

- closes the link at once if that address is nobody it answers (no listed
  telemetry requester, no listed updater);
- closes a link whose other end has said nothing of the kind 30 seconds
  after it came up;
- closes a link nothing has come over for five minutes. Keepalives do not
  count.

It looks at its links on every pass of the main loop, also while a message
is in hand.

**A message on a link** is LXMF's: the address it is for, the sender's
address, the signature, the list. The node checks that it is for its own
address and then treats it exactly as a message in a packet of its own: the
same listed senders, the same checks in the same order, the same proof only
after the signature was checked, the same rules against a message played
back ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9,
[FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md)).

The one difference is where the sender's key comes from. If the other end
of the link has shown that it is the sender, that key is used, and the
sender's announce is not needed. Otherwise the key comes from the announce,
as before, and is asked for when it has not been heard.

**A message that cannot be checked yet.** A message under a listed address
whose key the node does not have waits up to 20 seconds for it; the node
asks for the sender's announce meanwhile. Whoever knows a listed address
can send such messages, signed by anybody. A message whose key is at hand
does not wait behind them:

- the telemetry responder has one request in hand. One that waits for a
  key is dropped for a request that can be checked at once, from the same
  requester or another;
- the update responder queues eight messages. A message at the head of the
  queue that waits for a key is dropped as soon as one that can be checked
  is in the queue, and when the queue is full, a message that can be
  checked takes the place of the first that cannot.

A genuine message that waits for its sender's announce can so lose its
place to another. Its sender asks again; over a link it would not have
waited.

**The answer** goes on the link only when the other end has shown that it
is the peer the answer is for. A signed request says who wrote it, not who
sent it over this link: somebody who got hold of a listed requester's
request and sends it over a link of their own must get no answer there.
(A request is encrypted to the node on its way, so nobody who only hears
it can do that. The rule does not rest on it.) Then:

- LXMF as Sideband uses it shows who it is only after its first message on
  the link was acknowledged. The answer waits up to 20 seconds for that.
- It goes a quarter of a second after the identification at the earliest:
  LXMF identifies first and starts listening on the link right after.
- If the identification does not come, or the link has gone meanwhile, the
  answer goes in a packet of its own, by a route, as an answer to a message
  in a packet does. Nothing is lost against before. A message whose link
  went before it was acknowledged is not acknowledged, and answered the
  same way.

An answer on a link is not sent again, and what the node keeps about the
way back to a peer (§9, "The way back") is neither used nor changed by it.

**On a node with a backbone**, the firewall lets the packets of a link in
that ends at the node itself. The link's request passes because it names
the node's address; the packets after it name only the link.

## What it costs the node

As [PERFORMANCE_STRATEGY.md](PERFORMANCE_STRATEGY.md) asks of every change.

| | |
|---|---|
| Flash | 6.4 KB (V4: 1,929,231 to 1,935,623 bytes) |
| Static RAM | none (V4: 91,980 bytes before and after) |
| Heap | Reticulum's object for each link, three at most, freed when the link closes. Not measured |
| Loop time | nothing per forwarded packet. A link request answered: one key agreement and one signature, in the pass it arrives in. An identification: one signature check. Per pass of the main loop: a look at three slots, also with a message in hand; a pass in which the address announces does no step of a message |
| Flash writes | none |
| Airtime | per request over a link, the node's link proof (118 bytes) more than in packets; per link closed by the node, a link close (99 bytes). On a link nothing comes over, the other end sends a keepalive, which the node answers with one, about 20 bytes each: every six minutes where the round trip takes 1.75 s or more, and more often the faster the link. The collector's link does not last that long; an updater's, while it waits, can |

## What the collector and the updater do

Both have `--delivery`:

| | |
|---|---|
| `packet` | Every message in a packet of its own, as up to 2.0.5. |
| `link` | Over a link, and never in a packet. |
| `auto` | The default. |

Over a link, both set the link up themselves, show who they are before
they send anything else, send the message LXMF would send, and take the
answer from the link. The node so has the key before the first message
comes, and can answer at once.

**The collector** (`rgnode_telemetry.py`) sets up a link for one request
and closes it when the request is done with. With `auto` it asks a node the
way the node last answered, starting with a packet. After a request in a
packet that the node left unanswered, the next goes over a link. After one
over a link left unanswered, the next goes in a packet again only if the
node has answered a packet since the collector started; a node that never
has is asked over a link again. So a node whose packets are answered stays
on packets, which cost less, until one request is lost; from then on it is
asked over a link for as long as that is answered. One that acknowledges
and cannot answer is asked over a link at the next retry, two minutes
later, and from then on. When the link does not come up, as to a node on
firmware up to 2.0.5, the same request goes in a packet in what is left of
its time. The log says which way a request went, and
`rgnode_telemetry_reply_over_link` which way the last answer came.

**The updater** (`rgnode_update.py`) keeps one link to the node for a run
and closes it at the end. With `auto` it sends over a link when one comes
up. When none does, the message goes in a packet. A node that has never
taken a link is tried twice and then left on packets for ten minutes; one
that has taken a link before is tried again with every message, since it
may be restarting into its trial. After two answers that did not come over
a link, the link is closed and the next message sets up a new one: a node
that restarted knows nothing of the old one.

A Reticulum instance that is no transport node drops its path to a node
when a link to it did not come up, and asks for the path again unless it
asked in the last 20 seconds. So after such a link the updater waits for
the path to be back, 20 seconds at most, and asks for it itself, before
the message goes in a packet. The seconds a link takes to come up, or not
to, are not counted as the node's time to answer.

## Old and new together

| Node | Collector or updater | |
|---|---|---|
| new | old, or `--delivery packet` | As before: packets both ways. |
| new | new | Over a link where packets get no answer. |
| up to 2.0.5 | new, `auto` | The node does not answer link requests. After a request the node left unanswered, the collector's next one waits for a link that does not come up, some seconds a hop, and then goes in a packet; the updater waits for two, every ten minutes. Everything goes in packets, as before. |
| up to 2.0.5 | new, `link` | Nothing arrives. |
| new | Sideband, or any LXMF client that sends directly | A telemetry request now arrives, and is answered on the link. Before, it did not arrive. |

Nothing is stored differently, no setting is new, and no number in a
message has changed. A build with `-DLXMF_LINKS=0` takes no links, as up to
2.0.5.

## What this does not mend

- **The way to the node.** A link request needs the asker's route to the
  node, as a packet does. That route comes from the node's announces, which
  it sends every two hours.
- **A lost identification** is not sent again. The answer then goes in a
  packet, 20 seconds later, if the node has a route.
- **A link request costs the node airtime whoever sends it.** Four at once
  and then one a minute is what a stranger can have the node answer: a link
  proof each, and a link close when the link is closed for saying nothing,
  0.37 seconds of airtime a minute at SF8 and 250 kHz. A stranger can also
  use up those answers, and the next link request of a collector's goes
  unanswered; the collector's request after that goes in a packet.
- **A message has to fit one packet.** The node takes no resources over a
  link, so a message LXMF would send in more than one packet does not
  arrive. No message of a collector's or an updater's is that long.
- **LXMF as Sideband uses it still needs the node to have heard its
  announce.** It identifies only after its first message was acknowledged,
  and the node acknowledges only what it could check.
- **A request that was acknowledged counts as answered**, also when its
  reply then found no route. The same requester's next request inside a
  minute, over a link too, is turned away as too soon. The collector asks
  again two minutes later.
- **A message that waits for its sender's key can lose its place** to one
  whose key is at hand (above), also to one that then fails its check.

## Tests

- `tests/host/test_link_gate.cpp`: a link request the destination says no
  to gets no proof; a link's packets pass the firewall from the backbone,
  and those of a link the node does not have do not.
- `tests/host/test_lxmf_links.cpp`: the node's own code for the address
  and for telemetry, with the test as every peer: a link that is being set
  up, and one that has not yet said whose it is, keep their place against
  a stranger's requests; one that never came up gives it; a message that
  cannot be checked holds up no request that can, on a link or in a
  packet; the links are closed on time with a request in hand at every
  pass; a request whose link closed before its acknowledgement is answered
  in a packet. Six of the seven fail on the feature as first written.
- `tests/fuzz/fuzz_link.cpp`: the fuzzer plays the other end of real links
  to the address and sends what it likes over them, encrypted with the
  link's key: every kind of packet Reticulum has on a link, identifications
  of the collector and of a stranger, requests, and more links than the
  node keeps. `fuzz_inbound` has link requests to the address among its
  seeds; it found a link request asking for an MTU of 8 bytes, which the
  library took (`tests/host/test_link_mtu.cpp`).
- `tests/collector_checks.py` and `tests/update_checks.py`: which way a
  message goes, for each `--delivery`, with links that come up and links
  that do not.
- `tests/host_node/telemetry_interop.py`, the runs `links` and `links-off`,
  and `over-a-link` in the run `lora-only`: the node's code against Python
  Reticulum and LXMF ([CONTRACT_TESTS.md](CONTRACT_TESTS.md)).
- `tests/host_node/update_interop.py --delivery link`: every run of the
  update tests with the updater sending over a link. `not-kept-out`, in
  the run `gateway`, either way: ten messages under the address of a
  listed updater the node has never heard, and the other updater's status
  request right after them is answered at once.

The rules for links, and for what a message may wait for, were also written
as a model (TLA+) and checked with TLC, and the node's own code was run
beside the model over random sequences of what peers can do, step by step.
The places kept for links being set up, the rule for messages that cannot
be checked, the links looked at on every pass and the answer to a request
whose link closed early come from that.

Not run on a board.
