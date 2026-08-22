# ESP32-C3 Wi-Fi Bridge

A companion firmware that lets an ESP32-C3 board (e.g. an [Xteink X4](https://www.xteink.com/products/xteink-x4)) act as a **Wi-Fi front end** for UARTSwitchCon, without needing Bluetooth Classic hardware itself.

## Why this exists

UARTSwitchCon's ESP32 firmware (`../ESP32`) emulates a Joy-Con/Pro Controller over Bluetooth Classic HID - that's the only way real Switch controllers pair, and it's a hard requirement of the pairing protocol. The ESP32-C3's radio is BLE-only; it has no Bluetooth Classic hardware and cannot do that leg, on any board. See the top-level README and `../ESP32/README.md` for the full explanation.

This firmware doesn't try to work around that. Instead it splits the job in two:

```
 phone/PC browser --Wi-Fi--> [ESP32-C3: this firmware] --wired UART--> [ESP32-WROOM-32D: ../ESP32 firmware] --Bluetooth Classic HID--> Nintendo Switch
```

- The **C3** hosts a small mobile-friendly web page, and relays whatever buttons/stick position the page reports to the WROOM-32D over a wired UART link, using the exact same wire protocol as `../AVR/source/firmware/utils/client.py` (handshake, packet layout, CRC8).
- The **WROOM-32D** runs the unmodified firmware from `../ESP32` and does 100% of the Bluetooth Classic HID work. It has no idea its commands are coming from a web page instead of a PC.

This also happens to match the project's original purpose - the top-level README notes UARTSwitchCon was built for [ClubchatGames](https://github.com/nullstalgia/ClubchatGames) (chat-plays-Switch). A Wi-Fi-reachable web controller is a natural fit for that.

## Wiring

Connect the two boards directly:

| C3 pin (Kconfig-configurable, default) | WROOM-32D pin |
|---|---|
| TX - GPIO9 | RX - see `../ESP32/README.md` (UART2: GPIO26) |
| RX - GPIO7 | TX - see `../ESP32/README.md` (UART2: GPIO19) |
| GND | GND |

Use UART2 on the WROOM-32D side (GPIO19/26), not the default UART0 pins - those are usually shared with the onboard USB-serial bridge used for flashing/logs, and you don't want this link fighting with that. You'll need to change `UART_NUM`/`UART_TXD_PIN`/`UART_RXD_PIN` in `../ESP32/source/firmware/main/main.c` accordingly.

**On the Xteink X4 specifically, the pin budget is tight.** Cross-checking a working community sample ([CidVonHighwind/xteink-x4-sample](https://github.com/CidVonHighwind/xteink-x4-sample)) against a reverse-engineered schematic ([sunwoods/Xteink-X4](https://github.com/sunwoods/Xteink-X4)) gives this accounting:

| Pins | Used for |
|---|---|
| GPIO4, 5, 6, 8, 10, 21 | e-paper display (DC, RST, BUSY, SCLK, MOSI, CS) |
| GPIO0, 1, 2, 3 | battery ADC, buttons (power + two resistor-ladder groups) |
| GPIO7, 12 | SD card (MISO, CS - shares SCLK/MOSI with the display) |
| GPIO18, 19 | native USB (flashing/console) |

That leaves **GPIO9 as the only clearly-unclaimed pin** - and it's the boot-mode strapping pin. The defaults above use it as TX only (an output the C3 itself drives after boot completes, which is boot-safe since the chip's internal pull-up holds it in the "normal boot" state during the strapping-sample window before your code runs) paired with GPIO7 for RX, which means **giving up the SD card slot** to make this link work. If you don't use the SD card, this is a reasonable trade; if you do, you'll need to find a different pair of pins (or a different physical connection point) and update both `UARTBRIDGE_UART_TX_PIN`/`UARTBRIDGE_UART_RX_PIN` via `idf.py menuconfig`. Either way, confirm the board still boots normally with the wire connected before relying on it - I haven't been able to test this on real hardware.

**On a different sealed board**, the USB port typically only exposes USB-Serial/JTAG (for flashing), not a raw UART header - you'll need to find two free, actually-broken-out GPIOs (solder pads, a debug header, or an unused button/expansion pin) and reassign the C3-side pins to match.

## Building

```sh
cd ESP32-C3-Bridge/source/firmware
idf.py set-target esp32c3
idf.py menuconfig   # set Wi-Fi SSID/password and UART pins under
                     # "UARTSwitchCon Bridge Configuration"
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

On boot the C3 joins your Wi-Fi network (station mode, so it's reachable by anyone else on your LAN - e.g. a chat bot), then serves the controller page at its IP address on port 80. The serial monitor logs the IP it got via DHCP.

## Using it

1. Flash `../ESP32` (unmodified) onto the WROOM-32D and wire it up per above.
2. Flash this firmware onto the C3.
3. Open `http://<c3-ip-address>/` in a browser (phone or PC).
4. Hold/drag the on-screen buttons and stick. The page posts the current state to the C3 every 50ms; the C3 forwards it to the WROOM-32D over UART, which drives the Switch.

The controller state (buttons, D-pad, left stick) uses the same bit layout as `client.py`'s `BTN_*`/`A_DPAD_*` constants, so if you want to drive it from something other than the bundled web page (a chat bot, a game controller on a PC, etc.), you can `POST` the same JSON shape directly to `/input`:

```json
{ "buttons": 4, "dpad": 8, "lx": 128, "ly": 128 }
```

`buttons` is the 16-bit bitmask from `client.py` (`BTN_A = 0x0004`, etc.), `dpad` is one of the `A_DPAD_*` values (`0x08` = center), and `lx`/`ly` are raw stick bytes (128 = center). The right stick isn't exposed by this bridge - it's always sent centered, which the WROOM-32D firmware's Joy-Con-L simplification logic already treats as "no input" and falls back to D-pad/left-stick.

## What this firmware does *not* do

It never touches Bluetooth. All Switch pairing, HID reports, and protocol quirks live entirely in `../ESP32`. If that firmware or the Switch-side protocol changes, this bridge doesn't need to know - it only ever speaks the UART wire format.
