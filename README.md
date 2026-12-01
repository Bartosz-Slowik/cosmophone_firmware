# cosmophone_firmware

## Board connectors (ESP32-4848S040 / JCZN)

Pinout transcribed from the manufacturer's [power/connector schematic](../cosmophone/Module%20docs/5-IO%20pin%20distribution/1.png)
and [main-board schematic](../cosmophone/Module%20docs/5-IO%20pin%20distribution/2.png).
Check the board's pin-1 marker before wiring; connector orientation is not shown here.

### P1 — power and UART

| Pin | Signal | ESP32-S3 connection |
| ---: | --- | --- |
| 1 | VIN | Board VIN |
| 2 | TXD0 | GPIO43 / U0TXD |
| 3 | RXD0 | GPIO44 / U0RXD |
| 4 | GND | Ground |

The schematic does not specify the permitted VIN range or current.

### P7 — audio

| Pin | Signal |
| ---: | --- |
| 1 | VON — amplifier output |
| 2 | VOP — amplifier output |

These are speaker-amplifier outputs, not GPIO or ground. The schematic labels P7 as a
2-pin connector, but also depicts pins 3 and 4 connected to GND; verify the fitted
connector and its pinout on the board before using it.

### H1 — 8-pin header

| Pin | Schematic label | ESP32-S3 connection |
| ---: | --- | --- |
| 1 | GND | Ground |
| 2 | GND | Ground |
| 3 | Relay1 | GPIO40 / I2S DIN |
| 4 | U0RXD | GPIO44 / UART0 RX |
| 5 | Relay2 | GPIO2 / I2S LRCLK |
| 6 | U0TXD | GPIO43 / UART0 TX |
| 7 | Relay3 | GPIO1 / I2S BCLK |
| 8 | 5V | 5 V |

H1's Relay1–3 pins are shared with the audio I2S signals, not separate GPIOs.
GPIO43/44 are also the UART0 signals shared with P1. Do not connect relay coils
directly to ESP32 GPIO pins; use suitable driver circuitry.

## Meshtastic UART prototype

The firmware uses H1 pins 3 and 7 for UART1, keeping the UART0 debug/USB-serial
lines isolated:

| H1 pin | CosmoPhone signal | Connect to Meshtastic node |
| ---: | --- | --- |
| 1 | GND | GND |
| 3 | GPIO40 / UART1 RX | TX |
| 7 | GPIO1 / UART1 TX | RX |

UART signals are 3.3 V logic; cross-connect TX and RX. Use a separate regulated
power supply for the radio board during breadboard testing and connect its ground
to H1 pin 1. H1 pin 8 is 5 V, but the available current is not specified; do not
power a LoRa board from it until its peak current and the CosmoPhone supply
capacity are verified.

H1 pins 3 and 7 are also connected to the onboard audio amplifier's I2S inputs.
The current firmware does not use audio, but audio may be affected while this
UART is active.

Configure the radio's Meshtastic Serial module as enabled, `TEXTMSG`, and
38400 baud. Set the radio's `rxd` to its pin wired to H1 pin 7, and `txd` to its
pin wired to H1 pin 3. The CosmoPhone app sends broadcast text on the default
channel and displays received messages; it does not provide direct messages or
node management. See the [Meshtastic Serial module
documentation](https://meshtastic.org/docs/configuration/module/serial/).

Use a Meshtastic-supported ESP32-S3/SX1262 board for the radio side, such as a
LILYGO LoRa T3-S3. I found no generic ESP32-C5 target in the current official
device list; see the [supported hardware
overview](https://meshtastic.org/docs/hardware/devices/).
