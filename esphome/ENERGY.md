# Lifetime energy, assist mode distances and battery values

The Flow app shows how much energy the battery has delivered over its whole
life (for example "20.0 kWh") and how far the bike has been ridden in each
assist mode, including OFF. Battery capacity, charge cycles and the drive
unit's operating hours are also available. None of this is part of the
official Live Data Interface (LDI). It all comes from Bosch's older
proprietary BLE protocol, which the bridge speaks just enough of to read these
values.

Enable them under the `bosch_ebike_ldi` sensor platform (see
[example-bridge.yaml](example-bridge.yaml)):

```yaml
sensor:
  - platform: bosch_ebike_ldi
    energy_delivered:
      name: "eBike Energy Delivered"
    drive_unit_operating_hours:
      name: "eBike Drive Unit Operating Hours"
    battery_capacity:
      name: "eBike Battery Capacity"
    battery_health:
      name: "eBike Battery Health"
    charge_cycles:
      name: "eBike Charge Cycles"
    assist_mode_distances:
      - mode: "OFF"
        name: "eBike Distance OFF"
      - mode: "ECO+"
        name: "eBike Distance ECO+"
```

`mode` is the mode name as the bike reports it (as on the display, not case
sensitive) or its internal mode ID. After the first read the log lists every
active mode, for example
`assist mode slot 1: name 'ECO+', mode ID 'A100ECOP37', distance 100.0 km`,
so you can copy the names from there. Matching by name means reordering the
modes in the Flow app does not mix up the statistics.

Battery health is the battery's own state-of-health value. Charge cycles are
full-cycle equivalents (two half charges count as one).

All of these are **experimental** and so far tested on one bike (Smart
System).

## How the bridge reads them

The bike only answers this protocol on a connection where **the bike is the
peripheral**, i.e. where something connects to the bike the way the Flow app
or nRF Connect does. On the LDI link it is the other way round (the bike
connects to the bridge as an accessory), and there the bike never responds,
even when the bridge sends exactly the app's bytes.

The bike uses the same Bluetooth address for both kinds of connection, and
only one connection between two devices is possible at a time. So every read
is a short cycle:

1. The bridge drops the LDI link on purpose and stops advertising.
2. It connects to the bike (bridge = central) and encrypts the link with the
   key from the existing LDI pairing. With LE Secure Connections that key is
   valid in both directions, so no new pairing is needed. The bridge never
   pairs anew on this connection, so it cannot replace the LDI bond.
3. It reads the values (see the protocol below) and disconnects.
4. It advertises again and the bike reconnects over LDI.

The whole cycle takes about 5 seconds (measured: about 2.5 s for the read and
1.7 s for the bike to reconnect). During that pause Home Assistant keeps
showing the bike as connected with its last live values. If the bike has not
reconnected after 60 s (e.g. it was switched off), it is reported as
disconnected after all.

Timing: the first read happens about 12 s after the bike connects. Until a
read has succeeded on that connection, failures are retried every 10 s (at
most 5 times); after that the value is read once a minute. All of these can
be changed in the `bosch_ebike_ldi:` block:

```yaml
bosch_ebike_ldi:
  energy_first_delay: 12s      # first read after the bike connects (min 5s)
  energy_retry_interval: 10s   # retry interval until the first success (min 10s)
  energy_retry_count: 5        # max fast retries (0-255)
  energy_read_interval: 60s    # regular interval afterwards (min 30s)
```

The config dump in the log (printed whenever a log viewer attaches) shows the
result of the last attempt, for example
`Phone-style reads (energy, assist modes): last read succeeded`.

## Protocol

The readings below are made-up examples, not values from a real bike.

| | |
|---|---|
| Service | `00000010-eaa2-11e9-81b4-2a2ae2dbcce4` |
| Notify characteristic (bike → client) | `00000011-eaa2-11e9-81b4-2a2ae2dbcce4` |
| Write characteristic (client → bike, write without response only) | `00000012-eaa2-11e9-81b4-2a2ae2dbcce4` |
| Data ID | `0x009c` (battery) |
| Encoding | protobuf field 1, unsigned varint, Wh |

The bike also offers this service on the LDI link (same handles), it just
never talks there.

### Transport framing

Every ATT value (notification or write) is a sequence of frames:

```
[type:1][len:1][data:len] [type:1][len:1][data:len] ...
```

| type | meaning |
|---|---|
| `0x10` | control frame |
| `0x20` | data fragment, more follows (append `data` to a buffer) |
| `0x30` | data frame, or last fragment (append, then process the buffer) |

### Session setup

1. Enable notifications on `0x0011` (the bridge writes `00 00` then `01 00`
   to the CCCD, like the Flow app).
2. The bike sends control frames, starting with `10 02 01 03 10 03 04 00 f4`.
3. The client answers with:
   ```
   10 02 01 03  10 03 04 00 f4  10 02 03 01  10 02 03 02 ... 10 02 03 07
   ```
4. From then on the bike also sends requests of its own (IDs `0x2002`,
   `0x2010`, `0x2030`, `0x2100`). Answering them is not needed for reading
   `0x009c`; the bridge ignores them.

No authentication is needed: the Flow app's certificate-like exchange (IDs
`0x2121`/`0x2069`) is not required, and nRF Connect got the value without it.

### Reading `0x009c`

Request (client → bike), `NN` = transaction counter:
```
30 05  40 80 80 9c NN
```

Response (bike → client):
```
30 09  00 9c  c0 80 1N  08 a0 9c 01
       └ID──┘ └header┘  └ field 1 = 20000 Wh
```

Parse rule for bike → client messages: if bit 7 of the first byte is set,
it is a push (`id = ((d[0] & 0x7f) << 8) | d[1]`, payload from byte 2);
otherwise it is a response (`id = (d[0] << 8) | d[1]`, payload from byte 5).

### Distance per assist mode

1. Plain reads of `0x184e` (active mode IDs in slot order, repeated
   `{1: {1: mode ID}}`) and `0x180c` (slot names, repeated string, slot 0 =
   `OFF`). Slot 0 is always OFF, with the mode ID `"0"`.
2. One parameterised read of `0x108c` per slot, with the mode ID as protobuf
   field 1. The op byte `4N` carries the slot index N, and the response status
   `5N` returns it:
   ```
   30 LL  40 80 90 8c 4N  0a SS <mode ID>      (LL = 7 + SS)
   30 08  40 80 90 8c 40  0a 01 30             (OFF)
   ```
3. Response: `10 8c c0 80 5N {1: {1: distance_m, 2: unknown}}`.

On the test bike the five distances (OFF, ECO+, ECO, TOUR+, AUTO) matched the
Flow app and added up to the odometer.

Field 2 is exposed via `assist_mode_energies:` (same `mode:` matching) and is
most likely the motor energy per mode in Wh: it gives plausible consumption
per mode (lowest in ECO+, highest in TOUR+), it did not change when the
bike was pushed 2 m in ECO+, and the sum stays below the battery's
total energy delivered (the rest: light, electronics, losses). Unverified.

### Battery and drive unit values

Plain reads like `0x009c`, value in protobuf field 1 (a value of 0 comes back
as an empty payload). Names from a USB diagnosis report
([bosch-bes3-reader](https://github.com/rweijnen/bosch-bes3-reader)); units
checked against the owner's values, since some units in that report are off
(it shows hours as "s", and 0.1 Wh steps as "Wh").

| ID | Name (USB report) | Unit | Sensor | Example |
|---|---|---|---|---|
| `0x1819` | POWER_ON_TIME | h | `drive_unit_operating_hours` | 500 (unit matches the owner's reading) |
| `0x00b4` | TOTAL_ENERGY | 0.1 Wh | `battery_capacity` | 5000 = 500.0 Wh (scale matches the cloud value) |
| `0x00d8` | STATE_OF_HEALTH | % | `battery_health` | 90 (matches the USB report) |
| `0x0096` | NUMBER_OF_FULL_CHARGE_CYCLES | 0.1 | `charge_cycles` | 400 = 40.0 (scale matches the owner's value) |

| `0x00b0` / `0x00b1` | FULL_CHARGE_CYCLES_ON_BIKE / _OFF_BIKE | 0.1 | `charge_cycles_on_bike` / `_off_bike` | 25.0 / 15.0 (sum = full charge cycles) |
| `0x0091` | REMAINING_ENERGY_FOR_RIDER | 0.1 Wh | `remaining_energy_for_rider` | 300.0 Wh, falls slowly while switched on |
| `0x0092` | REMAINING_ENERGY | 0.1 Wh | `remaining_energy` | 310.0 Wh (USB only so far) |
| `0x008c` | PRESENT_CELL_VOLTAGE (pack voltage) | mV assumed | `pack_voltage` | 36.000 V (USB only, raw scale unverified) |
| `0x009d` | DURATION_IN_THERMAL_PROTECTION | s assumed | `thermal_protection_time` | 0 (USB only, unit unverified) |
| `0x1809` | ASSIST_MODE (slot index) | – | text sensor `assist_mode` | 1 = ECO+ |

The values marked "USB only" were read with the USB diagnosis tool but not
yet over BLE. The bridge requests them anyway. If the bike refuses one
(error reply: requester byte without bit 7, payload = error code), the log
shows `bike refused 0x…, error code N` once and that sensor stays
unavailable; the read cycle does not wait for it. After the first read the
log also lists every value with its raw number, so the scales can be checked.

The current assist mode (`text_sensor` platform, `assist_mode:`) maps the slot
index from `0x1809` to the names from `0x180c`. It is only refreshed once per
read cycle, so it shows the mode at the last read, not live.

### Confidence

- Verified: the read works over the bridge with the existing LDI bond, and
  the raw value matches the Flow app (20000 → 20.0 kWh).
- Verified: the assist mode distances match the Flow app and sum to the
  odometer.
- Not yet verified: the Wh scale beyond that single match. A second reading
  after a ride should go up by roughly the energy used.
- Not yet verified: whether everything still matches after modes have been
  changed in the Flow app.

## Other bikes

No capture or per-bike setup is needed. Nothing in the code is specific to
one bike: the characteristics are found by UUID, the bike's address is taken
from the LDI connection, and encryption uses the bond created by the normal
bridge pairing. A bike that already works with the bridge should work with
`energy_delivered:` added.

Untested so far: other drive units and batteries, bikes with two batteries
(`0x009c` is probably the first battery only), and other bike firmware
versions. If it does not work, the config dump status shows the step that
failed; please report it together with the log.

## Not supported yet

- The dual-bike component (`bosch_ebike_ldi_dual`).
- Further values from the same protocol (stored fault count, a second
  battery via IDs + `0x0200`), which would use the same read cycle.
