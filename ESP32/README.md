The ESP32 interface is based off of [Nathan Reeves' BlueCubeMod](https://github.com/NathanReeves/BlueCubeMod) (and a fork of it, [OpenSwitchPad](https://github.com/agustincampeny/OpenSwitchPad)).

## Supported hardware

This firmware emulates a Joy-Con/Pro Controller over **Bluetooth Classic (BR/EDR) HID** - that's the only way real Switch controllers pair, and it's a hard requirement of the Switch's pairing protocol, not a choice made in this codebase.

**Only the original ESP32 (e.g. ESP32-WROOM-32D/32U, ESP32-WROVER) can run this firmware.** Its dual-core Xtensa radio is the only one in the ESP32 family with a Bluetooth Classic radio.

**ESP32-S3, ESP32-C3, ESP32-C6, and ESP32-H2 cannot run this firmware, on any board.** Their radios are BLE-only (Bluetooth Low Energy) - there is no Classic BT hardware to fall back to, so this isn't fixable in software. This applies to any board built around those chips, including the ESP32-C3-based Xteink X4. (Third-party projects like [MissionControl](https://github.com/ndeadly/MissionControl) let a *jailbroken* Switch accept non-Nintendo controllers, but as of this writing its BLE controller support is alpha/unstable and undocumented, and it doesn't change what these radios can transmit - it runs on the console, not the peripheral.)

If you want to drive this from a BLE-only board anyway, pair it with a WROOM-32D over a wired UART link instead of trying to make it do Bluetooth itself - see [../ESP32-C3-Bridge](../ESP32-C3-Bridge/) for a ready-made Wi-Fi-to-UART bridge that does exactly that.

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