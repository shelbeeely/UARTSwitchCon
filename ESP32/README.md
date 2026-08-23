The ESP32 interface is based off of [Nathan Reeves' BlueCubeMod](https://github.com/NathanReeves/BlueCubeMod) (and a fork of it, [OpenSwitchPad](https://github.com/agustincampeny/OpenSwitchPad)).

## Supported hardware

This firmware emulates a Joy-Con/Pro Controller over **Bluetooth Classic (BR/EDR) HID** - that's the only way real Switch controllers pair, and it's a hard requirement of the Switch's pairing protocol, not a choice made in this codebase.

**Only the original ESP32 (e.g. ESP32-WROOM-32D/32U, ESP32-WROVER) can run this firmware.** Its dual-core Xtensa radio is the only one in the ESP32 family with a Bluetooth Classic radio.

**ESP32-S3, ESP32-C3, ESP32-C6, and ESP32-H2 cannot run this firmware, on any board.** Their radios are BLE-only (Bluetooth Low Energy) - there is no Classic BT hardware to fall back to, so this isn't fixable in software. This applies to any board built around those chips, including the ESP32-C3-based Xteink X4. (Third-party projects like [MissionControl](https://github.com/ndeadly/MissionControl) let a *jailbroken* Switch accept non-Nintendo controllers, but as of this writing its BLE controller support is alpha/unstable and undocumented, and it doesn't change what these radios can transmit - it runs on the console, not the peripheral.)

If you want to drive this from a BLE-only board anyway (an ESP32-C3, for instance), pair it with a WROOM-32D instead of trying to make it do Bluetooth itself - see [../ESP32-C3-Bridge](../ESP32-C3-Bridge/) and [../espclaw-agent](../espclaw-agent/), both of which talk to this firmware wirelessly (no wire needed between the two boards).

## Wireless (ESP-NOW) input, alongside wired UART

In addition to the wired UART input described below, this firmware also listens for [ESP-NOW](https://www.espressif.com/en/solutions/low-power-solutions/esp-now) packets from a paired C3 board - see `espnow_link_init()`/`espnow_recv_cb()` in `source/firmware/main/main.c`. Both input paths run simultaneously and share the same button-mapping logic (`apply_synced_packet()`); whichever last delivered a valid packet is what's currently driving the controller. If the wireless link goes quiet for `UARTSWITCHCON_ESPNOW_TIMEOUT_MS` (default 1000ms) after syncing, it's neutralized automatically rather than left stuck.

To use it: set `UARTSWITCHCON_WIFI_SSID`/`_PASSWORD` via `idf.py menuconfig` under "UARTSwitchCon Configuration" - the same network the C3 side joins (needed so both radios land on the same channel; this board doesn't need internet access from it). On boot the serial monitor logs this board's MAC address, which the C3 side needs for pairing (see `../ESP32-C3-Bridge/README.md` or `../espclaw-agent/README.md`). Optionally set `UARTSWITCHCON_ESPNOW_PEER_MAC` to the C3's MAC to reject packets from any other sender (a basic sanity filter, not real security - MAC addresses aren't authenticated over ESP-NOW).

## Wired UART input

Recommended UART Pins:

- Breakout board's USB-UART bridge
    - UART0
    - TX - TX
    - RX - RX
- UART2 if the bridge acts up. Needs an extra USB-UART bridge.
    - UART2
    - TX - 19
    - RX - 26
    
Additional packets for the BT conversation was gotten from the logs of: [JoyControl](file:///home/tony/git/UARTSwitchCon/ESP32/source/firmware/build/old) for Linux machines.

More fundamental bits of information for BT conversation was gotten from the amazing work from [dekuNukem and team at Nintendo\_Switch\_Reverse\_Engineering](https://github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering/).


---

## Building

This project uses the standard `idf.py`/CMake ESP-IDF build system (no forked toolchain needed anymore - the Classic Bluetooth HID Device API this firmware relies on, `esp_hidd_api.h`, has been part of mainline [ESP-IDF](https://github.com/espressif/esp-idf) for a long time now).

1. [Install ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/index.html) (v5.x recommended) and set up its environment (`. ./export.sh` or the equivalent for your shell).
2. From `ESP32/source/firmware`:
   ```sh
   idf.py set-target esp32
   idf.py build
   idf.py -p /dev/ttyUSB0 flash monitor
   ```

`sdkconfig.defaults` already enables Bluetooth Classic + the HID Device profile. Remember: `set-target` must be `esp32` - see [Supported hardware](#supported-hardware) above for why other ESP32 targets won't work.