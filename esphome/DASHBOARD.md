# Live ride dashboard on a tablet

An optional page served by the bridge itself at `http://<bridge-ip>/dash`:
large speed, cadence, rider power, rider torque (optional), battery and
odometer readouts, plus short history graphs for speed, cadence, power and
torque. It is meant for a tablet on the
handlebar or next to a trainer, including old devices like an **iPad Air 1 on
iOS 12**.

Component: [`components/ebike_dashboard`](components/ebike_dashboard).
Example: the `ebike_dashboard:` block in
[`example-bridge-mobile.yaml`](example-bridge-mobile.yaml).

## How it works

The page is plain HTML, ES5 JavaScript and canvas, with no libraries and no
internet access needed. It reads the `/events` stream of ESPHome's own
`web_server`. That stream pushes every sensor update as it happens, so the
page refreshes as fast as the bike sends data. Nothing is polled.

The history graphs live only in the browser. They start empty when the page
loads, and reloading the page clears them.

## Setup

1. `web_server:` must be enabled (the examples already have it).
2. Give the sensors you want to show an `id:` and add the block:

   ```yaml
   external_components:
     - source: github://f-fritz/ha-bosch-ebike@main
       components: [bosch_ebike_ldi, ebike_dashboard]

   ebike_dashboard:
     speed: ebike_speed          # all sensor entries are optional
     cadence: ebike_cadence
     power: ebike_power
     torque: ebike_torque        # rider_torque sensor; adds a third card
     battery: batt_soc
     odometer: ebike_odometer
     connected: ebike_connected  # binary sensor, shows "Bike not connected"
     history: 5min               # graph span, 30s..30min (default 5min)
     system_stats: true          # bridge CPU / RAM in the top bar (default)
     # path: /dash               # default
   ```

   If you build from a local checkout instead of GitHub, use
   `source: { type: local, path: components }`.
3. Flash, then open `http://<bridge-ip>/dash` on the tablet.

## Bridge CPU and memory load

With `system_stats: true` (the default), the top bar also shows the bridge's
own load, for example `CPU 23 / 4 % · RAM 52 % · free 140 kB (min 96)`:

- **CPU** is the load per core over the last 2 s (one value on the
  single-core ESP32-C3). It is measured from FreeRTOS run time stats, which
  the component switches on (`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`) and
  which need ESP-IDF 5.2 or newer.
- **RAM** is the used share of the internal heap. *free* is what is free
  now, and *min* is the lowest free value since boot. If *min* gets close to
  zero, the bridge is about to run out of memory.

These values do **not** come from sensors. The page polls a small JSON
endpoint, `<path>/sys` (default `/dash/sys`), every 2 s, so nothing is
published via MQTT or the native API. Set `system_stats: false` to remove
both the endpoint and the run time stats.

## On the iPad

- The tablet has to be on the **same network** as the bridge: your home WiFi,
  or on a ride the **same phone hotspot** the bridge uses.
- Safari > Share > **Add to Home Screen** opens the page full screen, without
  the address bar.
- iOS 12 cannot keep the screen on from a web page. Set
  *Settings > Display & Brightness > Auto-Lock* to **Never** while riding, or
  use *Guided Access*.
- Tap the top status bar to switch between the dark and light themes. The
  light theme is easier to read in direct sunlight.

## Status line

| Shown | Meaning |
|---|---|
| green **Live** | stream open, bike connected |
| amber **Bike not connected** | bridge reachable, but no BLE link to the bike |
| red **Bridge offline – reconnecting** | stream lost; the page retries every 2 s |
| *last update N s ago* | no new value for 5 s or more |

While the bike or the bridge is offline, the values are dimmed and the graphs
show a gap.
