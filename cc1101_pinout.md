# CC1101 433 MHz Module (blue, V2.0, SMA) – Pinout

Blue PCB marked **V2.0** and **433M**, with an SMA antenna connector and a 2×4 pin header (2.54 mm pitch). It is a common clone of the Ebyte **E07-M1101D-SMA**.

> The module's pin numbers are **not** the same as the CC1101 chip's pin numbers. The chip has 20 pins; the module brings out only the 8 you need.

## Header layout

Viewed from the component side, antenna on the left, header on the right:

```
          left         right
top     8  GDO2      7  MISO
        6  MOSI      5  SCK
        4  CSN       3  GDO0
bottom  2  VCC       1  GND    <- square pad
```

Pin 1 is the **square pad**. If the board is rotated or flipped, find it first and count from there. Odd pins are in one column, even pins in the other.

## Pin table

| Pin | Signal | Direction | Function | CC1101 chip pin | ESP32 GPIO* |
|---|---|---|---|---|---|
| 1 | GND | – | Ground | 16, 19, exposed pad | GND |
| 2 | VCC | Power in | Supply, **3.3 V only** | 4, 9, 11, 14, 15 | 3V3 |
| 3 | GDO0 | Output | Configurable: "packet received" signal, or raw data output in asynchronous (OOK) mode | 6 | 4 |
| 4 | CSN | Input | SPI chip select, active low | 7 | 5 |
| 5 | SCK | Input | SPI clock | 1 | 18 |
| 6 | MOSI (SI) | Input | SPI data into the module | 20 | 23 |
| 7 | MISO (SO / GDO1) | Output | SPI data out of the module | 2 | 19 |
| 8 | GDO2 | Output | Second configurable status/data output (optional) | 3 | 15 |

\* ESP32 pins as used in the Drátek wiring guide (VSPI bus). Other free GPIOs can be used if set in software.

## Electrical notes

- **Supply:** 1.8–3.6 V. Use the 3.3 V pin. **5 V or VIN will destroy the module.**
- **Logic levels:** 3.3 V. With a 5 V Arduino (Uno, Nano), put a level shifter on CSN, SCK and MOSI, or use a 3.3 V board such as an ESP32.
- **Current draw:**
  - Receiving: about 15–17 mA
  - Transmitting: up to about 30 mA
  - Sleep: about 200 nA
- **Antenna:** keep it screwed on. It sets the receive range as much as the transmit range.

## Receive-only use

- Pins 1, 2, 4, 5, 6 and 7 are **always required**. The chip has to be configured over SPI (MOSI) before it can receive anything.
- **Packets from another CC1101:** the data is read over SPI from the receive buffer, so GDO0 is only a "packet arrived" signal. It is useful but not strictly needed.
- **Existing 433 MHz remotes and sensors (OOK):** the chip outputs the raw received bits on a GDO pin and the microcontroller decodes them. Wire **both GDO0 and GDO2**, since the library decides which one carries the data.

## Arduino IDE setup (ESP32)

Library: **SmartRC-CC1101-Driver-Lib** (available in the Library Manager).

```cpp
#include <ELECHOUSE_CC1101_SRC_DRV.h>

void setup() {
  ELECHOUSE_cc1101.setSpiPin(18, 19, 23, 5);  // SCK, MISO, MOSI, CSN
  ELECHOUSE_cc1101.setGDO0(4);                // GDO0
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(433.92);
  ELECHOUSE_cc1101.SetRx();                   // receive mode
}
```

## Sources

- Texas Instruments, *CC1101 Low-Power Sub-1 GHz RF Transceiver* datasheet (SWRS061)
- Drátek wiring guide: <https://navody.dratek.cz/navody-k-produktum/bezdratovy-vysilac-a-prijimac-433-mhz-s-antenou-cc1101.html>