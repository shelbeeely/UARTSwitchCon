# PadPatch for PiShock 2023

PadPatch bridges the original Steam Controller to a Nintendo Switch using
PiShock 2023 hardware. It also supports browser and UART input.

The firmware targets the original ESP32 with Bluetooth Classic for the
Switch link and BLE for the Steam Controller link. BLE-only chips such as
the ESP32-C3 and ESP32-S3 cannot run this bridge. The installer and GPIO
assignments are for PiShock 2023. Other classic ESP32 boards need a board
port.

- [Install PiShock firmware](https://shelbeeely.github.io/UARTSwitchCon/)
- [PiShock setup, pairing, recovery, and OTA updates](ESP32/README.md)
- [Firmware architecture and hardware release checklist](ESP32/MAINTAINING.md)
- [Local network API](API.md)
- [USB serial controller protocol](Protocol.md)
- [GTA cheat catalog](cheats/catalog.json)

Based on [UARTSwitchCon](https://github.com/nullstalgia/UARTSwitchCon),
[Nathan Reeves' BlueCubeMod](https://github.com/NathanReeves/BlueCubeMod),
and [wchill's SwitchInputEmulator](https://github.com/wchill/SwitchInputEmulator).
Thanks to [mizuyoukan-ao](https://github.com/mizuyoukan-ao) for Switch firmware v12 support.
