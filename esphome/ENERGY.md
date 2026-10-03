# Lifetime battery energy (`energy_delivered`)

The Flow app shows how much energy the battery has delivered over its whole
life (for example "20.0 kWh"). This value is not part of the official Live
Data Interface (LDI). It comes from Bosch's older proprietary BLE protocol,
which the bridge speaks just enough of to read this one value.

Enable it with `energy_delivered:` under the `bosch_ebike_ldi` sensor
platform (see [example-bridge.yaml](example-bridge.yaml)). It is
**experimental** and so far tested on one bike (Smart System).

## How the bridge reads it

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
3. It reads the value (see the protocol below) and disconnects.
4. It advertises again and the bike reconnects over LDI.

The whole cycle takes about 5 seconds (measured: about 2.5 s for the read and
1.7 s for the bike to reconnect). During that pause Home Assistant keeps
showing the bike as connected with its last live values. If the bike has not
reconnected after 60 s (e.g. it was switched off), it is reported as
disconnected after all.

Timing: the first read happens about 12 s after the bike connects. Until a
read has succeeded on that connection, failures are retried every 10 s (at
most 5 times); after that the value is read once a minute.

The config dump in the log (printed whenever a log viewer attaches) shows the
result of the last attempt, for example
`Energy delivered (phone-style connection): last read succeeded`.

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

### Confidence

- Verified: the read works over the bridge with the existing LDI bond, and
  the raw value matches the Flow app (20000 → 20.0 kWh).
- Not yet verified: the Wh scale beyond that single match. A second reading
  after a ride should go up by roughly the energy used.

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
- Other values from the same protocol, such as distance per assist mode
  (`0x108c`), which would use the same read cycle.
