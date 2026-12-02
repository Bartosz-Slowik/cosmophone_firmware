# cosmophone_firmware

Firmware for the ESP32-4848S040 (ESP32-S3, 480x480 ST7701 RGB panel, GT911 touch). Requires PlatformIO Core 6.2 or newer.

## Game Boy / Game Boy Color

The **GAME BOY** menu entry runs `.gb` and `.gbc` games from a micro SD card, using the
[gnuboy](lib/gnuboy) core from [Retro-Go](https://github.com/ducalex/retro-go).

### Preparing the SD card

1. Format the card as **FAT32**.
   - Card of 32 GB or less: in Explorer, right-click the card, choose **Format**, set File system to **FAT32**, then **Start**.
   - Card larger than 32 GB: Windows' Format dialog only offers exFAT. Instead, run this in an administrator terminal, with `E:` replaced by the card's drive letter:
     ```
     format E: /FS:FAT32 /Q /V:COSMO
     ```
2. Copy your ROMs onto the card in this layout:
   ```
   E:\
   ├── roms\
   │   ├── gb\      .gb files  (e.g. Pokemon Red/Blue/Yellow)
   │   └── gbc\     .gbc files (e.g. Pokemon Gold/Silver/Crystal)
   └── saves\       created automatically
   ```
   - The ROM file on its own is all you need. No BIOS is required.
   - ROMs must not be zipped; only `.gb` and `.gbc` files are listed.
   - Both folders accept both extensions.
   - The game list shows the file name without the extension.
   - Use ROMs dumped from cartridges you own.
3. Insert the card, open **GAME BOY** from the menu and pick a game.

### Saves

The game's battery save goes to `saves\<rom name>.sav`, 3 seconds after the game writes it and again when you leave the game.
To use an existing save from another emulator, name it after the ROM and copy it into `saves\`.
Example: `saves\Pokemon Crystal.sav` for `roms\gbc\Pokemon Crystal.gbc`.

### Controls

The D-pad, **A** and **B** are translucent touch buttons drawn over the bottom of the game.
The empty strip under the game holds four buttons:
- **<**: saves and returns to the game list.
- **SELECT** and **START**.
- **HIDE/SHOW**: hides or shows the D-pad, A and B for a clear view of the game. They keep working while hidden.

### Limitations

- No sound yet. The board's DAC is disabled until the jumpers R21, R22 and R23 are soldered.
- The board has no real-time clock, so the in-game clock in Gold/Silver/Crystal doesn't advance while the device is off.

## Wi-Fi

Tap the gear in the menu to open **Settings**.
- **Networks:** scanned automatically; tap one to connect, or use **HIDDEN NETWORK**. Tap a saved network to reconnect, change its password or forget it.
- **Saved networks:** up to 8, stored in NVS. At startup the phone connects to the strongest one in range and reconnects after dropouts, without blocking the screen.
- **Clock:** set over NTP on every connection (time zone Europe/Warsaw) and shown in the menu header with the Wi-Fi signal.

Wi-Fi passwords and the Telegram bot token are stored in NVS without encryption.

## Memes

**MEMES** shows memes from r/ProgrammerHumor (via meme-api.com) or JBZD; tap the source button to switch. It needs Wi-Fi.
- **Next meme:** tap the image or swipe left.
- **Previous meme:** swipe right. The last few memes are kept.

The next memes are downloaded and decoded in the background, so they usually appear instantly.
JBZD has no API: its memes are read from the site's HTML, so a site redesign can break that source.

## Telegram

**TELEGRAM** is a two-way chat with one Telegram chat through your own bot. It needs Wi-Fi.

1. In Telegram, talk to [@BotFather](https://t.me/BotFather), send `/newbot` and copy the token it gives you.
2. On the phone, open **TELEGRAM**, tap **SETUP** and enter the token.
3. Choose **DETECT AUTOMATICALLY**, then send any message to your bot (or to a group the bot is in). The phone picks up that chat.
   Alternatively, choose **TYPE CHAT ID** and enter it yourself.

Messages you write are sent by the bot. Replies in that chat appear as bubbles with the sender's name.
Drag the list down to see older messages; the history is kept until the phone restarts.
Keep the bot token private: anyone with it can control the bot.

## Meshtastic

**MESHTASTIC** sends and receives text messages on the default channel of a Meshtastic radio connected to header H1.
It uses UART1 at 38400 baud, so the phone's USB/debug serial port (UART0) stays free.

| H1 pin | CosmoPhone signal | Connect to radio |
| ---: | --- | --- |
| 1 | GND | GND |
| 3 | GPIO40 / UART1 RX | TX |
| 7 | GPIO1 / UART1 TX | RX |

- **Logic level:** 3.3 V. Cross TX and RX.
- **Power:** power the radio from its own regulated supply and connect its ground to H1 pin 1. H1 pin 8 provides 5 V, but its current limit isn't documented, so don't power a LoRa board from it until that's checked.
- **Audio:** H1 pins 3 and 7 are also the audio amplifier's I2S inputs. Audio isn't used yet, but the two would conflict.

Configure the radio's Serial module ([documentation](https://meshtastic.org/docs/configuration/module/serial/)):
`serial.enabled = true`, `serial.mode = TEXTMSG`, `serial.baud = 38400`, `serial.rxd`/`serial.txd` = the radio pins wired to H1 pins 7 and 3, and `serial.echo = false`.
A Meshtastic-supported ESP32-S3/SX1262 board such as the LILYGO LoRa T3-S3 works as the radio.

After the app is opened once, the phone keeps receiving in the background (last 100 messages, until restart).
Messages show the sender's short name. The **?** button repeats this wiring and setup.

## Board connectors (ESP32-4848S040 / JCZN)

Transcribed from the manufacturer's power/connector and main-board schematics.
Check the board's pin-1 marker before wiring; the connector orientation isn't shown here.

### P1: power and UART

| Pin | Signal | ESP32-S3 connection |
| ---: | --- | --- |
| 1 | VIN | Board VIN |
| 2 | TXD0 | GPIO43 / U0TXD |
| 3 | RXD0 | GPIO44 / U0RXD |
| 4 | GND | Ground |

The schematic doesn't specify the permitted VIN range or current.

### P7: audio

| Pin | Signal |
| ---: | --- |
| 1 | VON (amplifier output) |
| 2 | VOP (amplifier output) |

These are speaker-amplifier outputs, not GPIO or ground. The schematic labels P7 as a 2-pin connector but also shows pins 3 and 4 connected to GND; check the fitted connector before using it.

### H1: 8-pin header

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

- **Relay1–3:** these pins are the audio I2S signals, not separate GPIOs. Don't drive relay coils directly from ESP32 pins; use driver circuitry.
- **Pins 4 and 6:** these are the same UART0 signals as on P1.

## License

The gnuboy core in `lib/gnuboy` is licensed under GPL-2.0 (see [lib/gnuboy/COPYING](lib/gnuboy/COPYING)).
Firmware builds that include it are therefore distributed under GPL-2.0.