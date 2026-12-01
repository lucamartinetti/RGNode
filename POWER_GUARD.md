# Battery guard: low battery and brownouts on solar nodes

A Heltec V3 or V4 on a small solar panel and a Li-ion cell runs the cell down
on a dark week. Without help it does not stop when the cell is empty:

1. The cell sags. A transmit burst (the V4's power amplifier draws about
   750 mA at 27 dBm) or a WiFi burst pulls the 3.3 V rail under what the chip
   needs, and it restarts: a **brownout**.
2. The restart draws the same bursts (WiFi starting, the radio's first
   frames), so it browns out again, every few seconds, all night.
3. Each start costs more than the node would have used running, and the cell
   ends up below its empty voltage, or its protection disconnects it. In the
   morning the panel first has to lift a deeply discharged cell, which ages
   it, and the node may hang in the loop while the charge current is still
   small.

The ESP32-S3's own brownout detector does not help: it watches the 3.3 V
rail, not the cell, and its default level (2.44 V) only trips after the rail
has already failed.

## What other firmware does

None of these were copied; they shaped the design.

- **RNode firmware** (markqvist) and **RTNode** before this change: no cut-off.
  The battery voltage is used for the display and the percentage only.
- **Meshtastic**: shuts down after about 10 low readings 20 s apart. Its
  cut-off for Li-ion is the bottom of its charge table, 3.10 V, which its own
  issue #5259 calls "basically useless" for ESP32 boards: the regulator drops
  out first. On ESP32 there is no check at boot; a node sleeps a day (routers)
  or for good. For nRF52 boards PR #12241 added what this guard does: a flag
  kept through the restart, a look at the battery at every wake before
  anything starts, and a higher voltage to come back on (3.525 V, 3.575 V
  while charging). Issue #9699 (nRF52 on solar) settled on 3.4 V off,
  3.7 V on. PR #11821: a board without a battery read a floating divider as a
  flat battery and slept for weeks.
- **MeshCore**: a cut-off of 3.40 V on Heltec boards in its companion firmware,
  from a single reading (its PRs #2627 and #3462 deal with transmit dips
  shutting nodes down at half charge), deep sleep with no timer wake, and on
  nRF52 a boot lock at 3.3 V. Issue #1572: a fixed lock voltage stops other
  cell chemistries from ever starting, so it must be a setting.

## What the guard does

On Heltec V3 and V4 builds (all `rttnode_heltec_*` environments), on by
default:

| When | Looks at | Sleeps if |
|---|---|---|
| A timer wake during a rest, first thing in `setup()` | one careful reading (the median of 15, divider on, radio asleep) | the cell is still below **wake above** |
| Any other start, before the display, WiFi, Bluetooth and the radio | the same | after a power-on, a brownout or a rest: below **wake above**; after an ordinary restart (a setting saved, a watchdog): below **sleep below** |
| While running, every second | the averaged reading the display shows | below **sleep below** for a whole minute (a reading above sleep below + 50 mV starts the minute again) |
| A second brownout restart in a row | — | always: 5 minutes, then 10, 20, 40, and at most an hour each time it happens again |

While it sleeps the node holds the radio's chip select high and, on a V4, the
front-end's power off (both RTC pads, held as MeshCore does on the V4); the
display's power and the battery divider are switched off as the firmware's own
power-off does. The wake releases the holds before anything uses those pins;
other starts leave the pins alone.
It wakes on its timer (**look every**, 30 minutes) to look again, or when PRG
is pressed. A press wakes it whatever the battery, so it can be seen and set
up; it runs until the battery is below sleep below for a minute (between the
two voltages it stays up).

A timer wake that finds the battery still low is back asleep within a
fraction of a second (the chip's own start, then about 30 ms of the guard),
before USB serial starts, so a week of looks every 30 minutes costs
less than a minute of running. The board's charger works on its own while the
chip sleeps.

No battery, or a reading outside 2.5–4.6 V (USB power alone, a floating
divider, a cell its protection has cut off): the guard never sleeps for a low
cell, but it still pauses after brownout restarts in a row, since a supply
that cannot carry the node (a panel in poor light with the cell cut off, a
weak USB supply) only restarts it again.

The brownout count is kept in RTC memory with the rest of the guard's record
(a CRC guards it: a brownout or a power cut may leave garbage there, which
then counts as nothing). It is forgotten after 15 minutes of running. A
brownout restart is also no longer counted by the firmware's boot-loop
detector, which would otherwise open the setup portal, and with it a WiFi
access point, on a flat battery.

### Settings

On the setup page, section "Battery Guard":

| Setting | Default | Range |
|---|---|---|
| Battery Guard | Enabled | |
| Sleep below | 3.40 V | 3.00–3.70 V |
| Wake above | 3.55 V | at least 0.10 V over sleep below, up to 4.10 V |
| Look every | 30 minutes | 5–240 |

The section also shows the battery now and the last sleep (why, at what
voltage, for how long, how many since power-on). Saved in NVS, namespace
`pguard`, not in the EEPROM image (whose free config bytes end at `0x2D7`,
below the firmware hash).

The voltages are the ones the display and telemetry show, on the board's
uncalibrated ADC: a board that reads high sleeps later than set (see the
simulation's `adc-reads-high`). One way to check a board: in full sun, while
charging has reached its constant-voltage phase, the cell is at 4.2 V; compare
what the node shows.

**Why these defaults.** The cut-off sits above where a V4 starts to brown out
on a transmit burst at a cold, nearly empty cell, and matches MeshCore's for
Heltec boards. Wake above was chosen with the simulator (`run.sh --sweep`):
above about 3.55 V uptime barely changes, but a node waits much longer to come
back after a bad spell (the longest outage in the dark-spell scenario: 40 h at
3.55 V, 114 h at 3.65 V); below it, it starts and stops more often. While the
panel charges, the reading is above the cell's resting voltage, so a node comes
back in daylight with a still low cell, runs while the sun lasts, and sleeps
again at night: that is the intended winter behaviour.

### What it logs (USB serial)

```
[Power] Start (power-on), cell 3.48 V: asleep for 30 min (low at start)
[Power] Awake after a rest (low at start, began with cell 3.48 V, 9 wakes, 270 min asleep): cell 3.56 V
[Power] Start (brownout), cell 3.71 V: asleep for 5 min (brownouts, 2 in a row)
[Power] cell 3.39 V for 60 s: asleep for 30 min, back above 3550 mV
[rttNode] Brownout restart: not counted as a boot loop
```

## In telemetry

With telemetry on (TELEMETRY.md), each reply carries the guard's record:

| No. | Prometheus metric | What it is |
|---|---|---|
| 4, bit 8 | `rtnode_battery_guard_on` | The guard is on. |
| 45 | `rtnode_battery_guard_sleeps_total` | Times the guard put the node to sleep, since power was last cut. |
| 46 | `rtnode_battery_guard_last_sleep_reason` | Why it last did: 1 low at start, 2 low while running, 3 brownouts. Only after a first sleep. |
| 47 | `rtnode_battery_guard_last_sleep_volts` | The battery when it last did. Only after a first sleep. |

A sleeping node does not answer, so a sleep shows as a gap in its readings.
The first reply after it says what the gap was: the sleep count has gone up,
with the reason and the voltage. While the node is still away, its last
reading tells a likely sleep from a node gone dark for another reason, for
example in a rule that holds back a "radio silent" alert:

```
last_over_time(rtnode_battery_guard_on[7d]) == 1
  and last_over_time(rtnode_battery_volts[7d]) < 3.55
```

(3.55 V being its "wake above"; the settings themselves are not sent.) The
count restarts from 0 after a power cut, as Prometheus expects of a counter.

## Code

- `PowerGuard.h`: the decisions, no Arduino in it.
- `PowerGuardEsp32.h`: measuring, the record in RTC memory, the settings,
  deep sleep and the pins. Three calls from `RNode_Firmware.ino`:
  `power_guard_early()`, `power_guard_boot()` (after `EEPROM.begin()`),
  `power_guard_loop()`.
- `Power.h`: `battery_read_volts()`, one reading, now shared by
  `measure_battery()` and the guard; on a V3, `init_pmu()` finds the divider's
  polarity once, since the guard calls it before `setup()` does.
- `FirewallConfig.h`: the setup page section.
- `Metrics.h`, `Telemetry.h`, `tools/rtnode_telemetry.py`: the record in
  telemetry replies.

## Tests

| What | Where | How |
|---|---|---|
| The decisions, with 400,000 random starts and random running readings against the rules above | `tests/native/test_power_guard.cpp` | `tests/native/run.sh` |
| The guard against a simulated node on a cell and a panel, months at a time | `tests/power_sim/` | `tests/power_sim/run.sh` (about 40 s) |
| The board code on ESP-IDF: reset reasons, RTC memory through restarts, the early check, the pins, the settings in NVS through a power cut | `tests/qemu_power/` | `tests/qemu_power/run.sh` (Espressif's QEMU, about a minute) |
| The whole V4 firmware starts with it | an emulator build of `rttnode_heltec_v4` with `RTNODE_EMULATED` (QEMU has no ADC, so the guard sees no battery there) | reaches the setup portal |

**Not run on a board.** Not covered by any of the above, and to check on a
bench: the real ADC readings against a meter; the deep sleep current with the
pins held (Heltec quotes about 20 µA); that a timer wake and the PRG button
wake it; that the radio and the front-end start normally after a guard sleep;
a real brownout (a bench supply turned down under transmit) and the reset
reason it gives. The setup portal itself (PRG held at start) does not watch
the battery. Espressif's QEMU cannot wake from deep sleep nor brown out,
so the emulator test stands in for both by restarting with the reset reason
they would give.

### The simulator

`tests/power_sim/power_sim.cpp` runs `PowerGuard.h` on a model: an NMC cell
(open-circuit voltage by charge, internal resistance that rises with cold and
near empty, a protection IC at 2.5 V), a panel through a 500 mA linear
charger, the board's current in each phase of a start and while running
(datasheet figures: about 110 mA with WiFi, 650 mA more while transmitting at
27 dBm), the regulator's drop, a brownout when the rail falls under 2.85 V
(swept 2.7–3.1 V), the ADC's noise and gain error, and RTC memory that a
brownout may wipe. Each scenario runs three firmwares on the same weather:
**none** (before this change), **guard**, and **cutoff-only** (a single
3.10 V cut-off after 10 readings 20 s apart and a day's sleep, the common
approach elsewhere).

Some results (`tests/power_sim/run.sh`; down h is the longest outage):

| Scenario | Firmware | Up % | Starts | Brownouts | Most starts in an hour | Lowest cell (open circuit) | Hours below 3.0 V | Down h |
|---|---|---|---|---|---|---|---|---|
| winter, 60 days | none | 41.7 | 92,261 | 92,262 | 515 | 3.00 V | 41.3 | 63 |
| | guard | 47.2 | 48 | 0 | 1 | 3.46 V | 0 | 22 |
| 12 dark days | none | 54.5 | 21,162 | 21,162 | 514 | 3.00 V | 2.6 | 302 |
| | guard | 56.6 | 15 | 0 | 1 | 3.46 V | 0 | 41 |
| LoRa only, small panel | none | 17.4 | 85,917 | 85,918 | 515 | 2.99 V | 26.8 | 250 |
| | guard | 30.1 | 30 | 0 | 1 | 3.46 V | 0 | 64 |
| worn cell at −8 °C | none | 43.6 | 73,341 | 72,576 | 515 | 3.14 V | 0 | 20 |
| | guard | 42.4 | 1,028 | 530 | 8 | 3.70 V | 0 | 1 |
| summer, busy radio, USB | all | 100 | 0 | 0 | 0 | | 0 | 0 |

The cutoff-only firmware does exactly what no guard does in every scenario
with a battery: the node browns out before the cell gets down to 3.10 V,
which is Meshtastic's issue #5259. Without a battery (`usb-no-cell`) it reads
the empty divider as a flat cell and sleeps for a day, which is Meshtastic's
PR #11821.

The worn, cold cell is one the guard cannot fix: it browns out on every
transmit even at 3.7 V. The guard spaces the attempts out to one an hour and
keeps the cell from being drained, but such a node needs a better cell or a
lower transmit power. `run.sh --check` (the default) holds the guard to these
rules in every scenario and on ten more random weather sequences of each
stressed one:
- at most 4 starts in any hour (10 for the worn cell, the first steps of its pauses);
- the cell never below 3.0 V and never cut off by its protection;
- brownouts at most 3 a day;
- uptime within 12 points of no guard;
- no sleeping for more than 2 hours while the cell is charged and charging.
