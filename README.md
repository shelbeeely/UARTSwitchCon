# UARTSwitchCon
ESP32 and Arduino (AVR) compatible, UART controlled Nintendo Switch controller emulators.

![](https://i.imgur.com/HjPuPFi.png) ![](https://i.imgur.com/OnOKpHm.png)

This is an amalgamation of the amazing works of [Nathan Reeves](https://github.com/NathanReeves/BlueCubeMod) and [wchill](https://github.com/wchill/SwitchInputEmulator).

Huge thanks to [mizuyoukan-ao](https://github.com/mizuyoukanao) for figuring out v12 Switch Firmware support!

This gives users an easy to use UART interface to automate/control their Nintendo Switch with their computer/anything with a configurable UART port.

The ESP32 can act as a Left or Right Joy-Con, or a Pro Controller. (Wireless only)

- Left Joy-Con is the recommended usage, as it has the least amount of fiddlyness.
- Requires an **original ESP32** (e.g. ESP32-WROOM-32D) - it emulates the controller over Bluetooth Classic HID, which only that chip's radio supports. ESP32-S3/C3/C6/H2 boards (including the ESP32-C3-based Xteink X4) are BLE-only and cannot run this firmware; see [ESP32/README.md](ESP32/README.md#supported-hardware) for details.
- Want to control it from a BLE-only board (like an ESP32-C3) or over Wi-Fi instead of a wired UART connection to a PC? See [ESP32-C3-Bridge](ESP32-C3-Bridge/) - it hosts a web controller on the C3 and relays commands to a WROOM-32D wirelessly over ESP-NOW (no wire between the two boards), which does the actual Bluetooth Classic HID work.
- Want an AI agent to decide the button presses instead of a person? See [espclaw-agent](espclaw-agent/) - a patch that adds Switch-control tools to [ESPClaw](https://github.com/Seeed-Projects/espclaw), a $5-chip LLM agent firmware that runs directly on ESP32-C3/S3 and relays its tool calls to a WROOM-32D over the same wireless ESP-NOW link.

A compatible USB-enabled AVR (Arduino Micro/ATMega32u4, ATMega16u2 (HoodLoader2? :3)) can act as a "HORIPAD S", which in turn acts like a Wired Pro Controller. (Wired only)

The protocol is described in Protocol.md. It is a carbon copy of SwitchInputEmulator's protocol, with the addition of SL and SR, and is used in both the ESP32 and AVR implementations. 

This was made for [ClubchatGames](https://github.com/nullstalgia/ClubchatGames), and has a few compromises for that project in mind. However, this should be more than compatible with many other games on the Nintendo Switch.
