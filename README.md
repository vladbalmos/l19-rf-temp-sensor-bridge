# l19-rf-temp-sensor-bridge

A 433 MHz receiver for GT-WT02 temperature/humidity sensors, built on a
Raspberry Pi Pico W (`rpi_pico/rp2040/w`) running Zephyr, with a CC1101
transceiver on SPI0 (wiring in [cc1101_pinout.md](cc1101_pinout.md) and
[app.overlay](app.overlay)). Decoded readings are published over MQTT, with
Home Assistant discovery.

## Configuration

The device stores four settings in flash:

| Key         | Meaning                                   | Required |
|-------------|-------------------------------------------|----------|
| `ssid`      | Wi-Fi network to join                     | yes      |
| `psk`       | Wi-Fi password (empty = open network)     | yes      |
| `mqtt_host` | MQTT broker host name or IP address       | no       |
| `mqtt_port` | MQTT broker port, 1–65535                 | no       |

Values are ASCII, at most 128 bytes each. The broker is used without
authentication.

### First setup: the access point

When no Wi-Fi network is stored, the device starts its own access point:

| | |
|---|---|
| SSID     | `l19_rf_receiver` |
| Password | `receiver01` |
| Device   | `192.168.4.1` (clients get an address by DHCP from `192.168.4.10`) |

Join that network, then send the settings to `192.168.4.1` port `3000` with
the configure script (below). The access point has no internet route, so a
phone or laptop keeps using its other connection for everything else.

The Wi-Fi mode is chosen only at boot: after saving the settings, reboot the
device (power-cycle it, or `kernel reboot cold` from the shell) to leave AP
mode and join the configured network. Nothing is published over MQTT while in
AP mode.

### Status LED (GP14, pin 19)

An LED on GP14, physical pin 19 (active high, through a resistor to GND)
shows the network state:

| LED                       | Meaning                                         |
|---------------------------|-------------------------------------------------|
| toggles every 500 ms      | joining the Wi-Fi network, or starting the AP   |
| double blink, 1 s pause   | access point running (setup mode)               |
| off                       | connected, with an IP address                   |
| 100 ms flash              | a new sensor reading was decoded                |

The double blink is 100 ms on, 100 ms off, 100 ms on, 1000 ms off.

If the Wi-Fi link drops (for example the router restarts), the device
notices within about 30 s, goes back to the 500 ms toggle and keeps trying
to rejoin until the network is back.

The timings are in [src/status_led.h](src/status_led.h), the pin in
[app.overlay](app.overlay).

`led off` in the [shell](#shell) turns the LED off until the next reboot.

### Sending settings: `scripts/configure.py`

```powershell
python scripts/configure.py ssid:MyNetwork psk:MyPassword mqtt_host:192.168.1.10 mqtt_port:1883
```

The device address and port come first and are optional. They default to
`192.168.4.1` and `3000`, where the device listens in setup access point
mode, so leave them out when your computer is joined to `l19_rf_receiver`.
The port can only be given after the address
(`python scripts/configure.py 192.168.1.50 3000 ssid:...`).

Pairs can also be given as alternating arguments
(`ssid MyNetwork psk MyPassword`). The script checks the values before
sending:

- `ssid` is required and cannot be empty.
- `psk` defaults to an empty string (open network).
- `mqtt_host` and `mqtt_port` are optional. `mqtt_port` defaults to `1883` and
  needs `mqtt_host`. Leaving both out keeps the broker already stored on the
  device.

Once the device is on your network, use the same script with its LAN address
(logged as `Network ready, IP address ...`, also shown in the MQTT `info`
topic) to change settings later. Every request must include the Wi-Fi
credentials, even when you only want to change the broker.

What takes effect when:

- **MQTT broker**: immediately; the publisher reconnects with the new broker.
- **Wi-Fi network**: after the next reboot.

### The TCP protocol

The script is a thin wrapper; any client can speak the protocol on port 3000:

1. Send a 2-byte big-endian body length (at most 1023).
2. Send the body: `key:value` lines separated by `\n` (`\r\n` is accepted).
   A value may contain `:`; only the first one splits the line. At most four
   pairs. Unknown keys are ignored.
3. Read the one-line reply, then the device closes the connection.

| Reply                        | Meaning |
|------------------------------|---------|
| `OK`                         | Settings saved |
| `MISSING SSID OR PSK`        | `ssid` missing or empty, or `psk` missing |
| `INVALID MQTT HOST OR PORT`  | Only one of `mqtt_host`/`mqtt_port`, an empty host, or a bad port |
| `MALFORMED KV PAIR`          | A line without `:`, an empty key, or an embedded NUL |
| `KEY VALUE PAIR IS TOO BIG`  | Key of 33+ bytes or value of 129+ bytes |
| `DUPLICATE KV PAIR`          | The same key twice |
| `KV PAIR COUNT EXCEEDED`     | More than four pairs |
| `FAILED TO SAVE SETTINGS`    | Flash write failed |

The whole request is validated before anything is saved, so a rejected request
changes nothing. A body longer than 1023 bytes is dropped with no reply. The
device waits at most 2 seconds for data.

### Resetting to factory state

`config erase` in the shell deletes every stored setting. After the next
reboot the device has no Wi-Fi network and starts the setup access point
again.

The same works without a shell: hold the reset button for 5 seconds. The
device erases every setting and reboots on its own into the setup access
point. Releasing earlier cancels it.

The button sits on GP13, physical pin 17, wired between the pin and
**3V3(OUT) (pin 36)**, with a 10 kΩ pull-down to GND and an optional 100 nF
across the button. Do not connect it to 5 V (VBUS/VSYS): the RP2040's pins are
not 5 V tolerant. A button held down at boot is ignored until it has been
released once.

## MQTT

`<gw>` is the device's MAC address in lowercase hex.

| Topic                    | Payload (all retained) |
|--------------------------|------------------------|
| `l19rf/<gw>/status`      | `online`, or `offline` (Last Will) |
| `l19rf/<gw>/info`        | `{"ip":"...","mac":"..."}`, sent on every connect |
| `l19rf/<gw>/gt-wt02/<ch>`| One JSON object per reading of sensor channel `<ch>` |

A reading looks like:

```json
{"channel":1,"id":163,"temperature":21.5,"humidity":45,"humidity_status":"ok",
 "battery":"ok","button":false,"rssi":-72,"copies":4,"ip":"192.168.1.50"}
```

`humidity` is `null` when the sensor shows LL/HH (`humidity_status` is then
`low` or `high`). `id` is random and changes when the sensor's batteries are
replaced. `rssi` is the strongest copy in dBm (or `null`), `copies` how many
copies of the frame were received.

Home Assistant discovers an "L19 RF receiver" device and one "GT-WT02 channel
N" device per channel heard, under the default `homeassistant/` prefix. A
channel's entities go unavailable after 10 minutes without a reading.

Nothing is published until `mqtt_host` is configured; `mqtt status` then
shows `no broker configured`, and readings received meanwhile are discarded.

## Shell

The Zephyr shell is available on the serial console and over telnet on port
23 of the device's IP address (live logs are shown while connected).

> **The telnet shell has no authentication.** Anyone on the same network can
> run every command below, including `config erase` and `kernel reboot`.

```powershell
telnet 192.168.1.50
```

Besides the custom commands below, the standard Zephyr commands are enabled:
`kernel` (including `kernel reboot cold|warm`), `net`, `wifi`, `gpio` and
`spi`.

### `config` — stored settings

| Command        | Description |
|----------------|-------------|
| `config erase` | Delete every stored setting (Wi-Fi, MQTT, anything else). Prints each deleted key. |

The running device keeps using the values already loaded (the current Wi-Fi
connection, the broker until its next reconnect). Reboot to apply:
`kernel reboot cold`.

### `led` — status LED

| Command      | Description |
|--------------|-------------|
| `led off`    | Turn the status LED off until the next reboot. |
| `led on`     | Turn it back on; it shows the current state immediately. |
| `led status` | Show whether the LED is enabled. |

The setting is not stored: the LED is always on after a reboot.

### `mqtt` — MQTT publisher

| Command          | Description |
|------------------|-------------|
| `mqtt status`    | Connection state, broker, last error, and the published / dropped / queued reading counters. |
| `mqtt reconnect` | Drop the connection and reconnect with the broker currently in settings. |

States: `waiting for network`, `no broker configured`, `connecting`,
`connected`, `waiting to retry`, `disabled (AP mode)`.

Readings wait in a queue of 8 while the broker is unreachable; when it is
full the oldest is dropped, and readings older than 10 minutes are discarded.

### `rx` — 433 MHz receiver

The receiver starts at boot. The `cc1101` commands `selftest`, `reset`,
`rssi` and `sleep` reconfigure the chip, so run `rx start` after using them.

| Command    | Description |
|------------|-------------|
| `rx start` | Configure the CC1101 for OOK and start decoding. |
| `rx stop`  | Stop decoding and put the CC1101 in IDLE. |
| `rx last`  | Latest GT-WT02 reading: ID, channel, temperature, humidity, battery, button, RSSI, age. |
| `rx stats` | Receiver state, GDO2 edge rate (since the previous `rx stats`), decoded rows, bad checksums, out-of-range frames, queue drops, RSSI sample counts. |
| `rx raw`   | Pulse timings (H = carrier, L = gap, in µs) leading up to the last long row. Useful for debugging the decoder. |

Pressing the TX button on a GT-WT02 sends a reading immediately.

### `cc1101` — transceiver diagnostics

| Command                       | Description |
|-------------------------------|-------------|
| `cc1101 selftest`             | Run every hardware check (SPI, chip ID, register read/write, GDO0/GDO2 wiring, crystal frequency, synthesizer calibration, PLL lock, RSSI noise floor) and print a PASS/FAIL summary. |
| `cc1101 info`                 | Chip ID, status, MARCSTATE, frequency, GDO levels. |
| `cc1101 rssi [seconds]`       | Enter RX and print the signal level as a bar graph every 100 ms (default 10 s, max 600), then the peak. |
| `cc1101 sleep`                | Power the chip down, for measuring sleep current (~0.2–1 µA). Run `cc1101 reset` afterwards. |
| `cc1101 reset`                | Reset the chip and set 433.92 MHz. |
| `cc1101 dump`                 | Hex dump of config registers 0x00–0x2e. |
| `cc1101 freq [hz]`            | Show the frequency, or set it (387000000–464000000). |
| `cc1101 read <addr>`          | Read a config (0x00–0x2e) or status (0x30–0x3d) register. |
| `cc1101 write <addr> <value>` | Write a config register (0x00–0x2e). |
| `cc1101 strobe <cmd>`         | Send a command strobe (0x30–0x3d) and print the status byte. |

Numbers accept decimal or `0x` hex. If the chip fails to initialise at boot,
the log suggests `cc1101 selftest`; the commands stay available so the
hardware can be debugged.
