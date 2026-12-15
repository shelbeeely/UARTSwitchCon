# PadPatch firmware maintenance

The PiShock's primary job is to bridge an original Steam Controller to a
Nintendo Switch. A firmware release must preserve simultaneous connections,
button delivery and reconnects. Keep networking experiments on a separate
branch until those checks pass.

## Source map

| File or directory | Responsibility |
| --- | --- |
| [steam_ble.c](source/firmware/main/steam_ble.c) | Steam BLE scan and reconnect, GATT discovery, Valve reports, mapping, haptics and telemetry |
| [phone.c](source/firmware/main/phone.c) | Input arbitration, macros and profile shortcuts, Wi-Fi, HTTP, ESP-NOW, MicroLink/Tailscale, OTA and standby |
| [main.c](source/firmware/main/main.c) | UART frame handling, input conversion, Classic HID connection and Switch reports, board startup and GPIO |
| [controller.html](source/firmware/main/controller.html) | Embedded web UI, browser controller, status, pairing and update controls |
| [Firmware build](source/firmware/CMakeLists.txt) | ESP-IDF build and PiShock-specific MicroLink patches |
| [SDK defaults](source/firmware/sdkconfig.defaults) | Dual-mode Bluetooth, Wi-Fi resource limits and OTA settings |
| [OTA layout](source/firmware/partitions_pishock_ota.csv) | Flash partitions and app slots |
| [Packaging](../tools/package_web.py) and [web installer](../web/) | Build artifacts, web flashing and OTA manifest |
| [Cheats](../cheats/) | Independently updated cheat catalog |
| [API](../API.md), [UART](../Protocol.md) and [ESP-NOW](../ESPNOW_REMOTE_PROTOCOL.md) | External interfaces |
| [CI workflow](../.github/workflows/esp32.yml) | Pinned SDK, firmware build, artifact packaging and Pages publishing |

## Input and diagnostics

1. The Steam Controller sends BLE notifications. `steam_ble.c` decodes and
   maps them. In `/status`, `steam_input_ms` tracks report freshness and
   `steam_pressed` shows the physical button mask.
2. `phone_read()` arbitrates Steam input, browser frames, sequences and
   macros. Input preview suppresses output. A browser release returns control
   to Steam, and stale browser input expires.
3. `main.c` converts the selected input into Switch button and stick fields.
   Its persistent HID task submits Classic Bluetooth report `0x30`.
   `switch_buttons` and `switch_report_ms` reflect report submission. Verify
   delivery on the Switch's **Test Controller Buttons** screen.

If Steam reports are fresh but output fields stay unchanged, check preview,
browser overrides and mapping. If the output fields change but the Switch
sees no buttons, trace the Classic HID link and handshake. With Wi-Fi off,
collect USB serial logs. On ESP-IDF 5.5.2, HCI opcode `0x200c` timing out
after uptime is a lead for BLE scan failure
([Espressif issue](https://github.com/espressif/esp-idf/issues/18217)).

## Build and recovery references

| Revision | SDK | Build result | PiShock result |
| --- | --- | --- | --- |
| [22420f9](https://github.com/shelbeeely/UARTSwitchCon/tree/22420f9157454c2ec1a76c7fbf1dde7c2d0a540e) | nullstalgia's patched ESP-IDF, `c7ca8808` | [Passed, recovery binary](https://github.com/shelbeeely/UARTSwitchCon/actions/runs/49088098356/artifacts/16665038827) | Hardware verification pending. Pre-migration recovery candidate |
| [ea8f4a5](https://github.com/shelbeeely/UARTSwitchCon/commit/ea8f4a5d07efdc50f22de43766fe215fdbe16d68) | ESP-IDF 5.5.2 | [CI run](https://github.com/shelbeeely/UARTSwitchCon/actions/runs/49265093995) | Simultaneous connection and input issues reported on the 5.5 line |
| [adc4b13](https://github.com/shelbeeely/UARTSwitchCon/pull/35) | ESP-IDF 5.5.3 | [Passed, test binary](https://github.com/shelbeeely/UARTSwitchCon/actions/runs/49422560400/artifacts/16823508880) | Hardware comparison pending |

Follow [setup and recovery](README.md) and [the OTA API](../API.md).
For an OTA-layout board, upload the app-only `PadPatch.bin` from the published installer files. The firmware artifact also contains the same app as `OpenSwitchPad.bin`. Keep
the recovery package locally. For USB recovery, use matching files from
one build. Verify the running revision after reboot.

## Hardware release checklist

Record the firmware SHA, visible version, SDK, board, Wi-Fi mode, Tailscale
state and result in the PR. Link a serial log when a check fails.

- [ ] Cold boot. Connect the Steam Controller first, then the Switch.
- [ ] Repeat with the Switch first, then the Steam Controller.
- [ ] Confirm buttons, stick movement and release on the Switch.
- [ ] Turn each controller link off and reconnect it while the other stays up.
- [ ] Repeat simultaneous play with the browser closed and with the dashboard
  open and browser input disabled. Confirm enabling and releasing browser
  input hands control back to Steam.
- [ ] Repeat in regular phoneless play. If standby changed, separately test
  timer wake and reset recovery.
- [ ] For OTA changes, verify reboot retains the new version and check that
  the manual restore action finds the prior image when present.
- [ ] For networking changes, repeat the controller checks with the networking
  feature enabled. Record Tailscale sign-in and whether remote `/status` works.

Keep hardware-dependent changes in a PR until the relevant checks pass.
CI verifies builds and packaging. Hardware verifies the two controller links.

## Remote debugging

For gameplay troubleshooting, start with local `/status` or USB serial.
Regular phoneless play disables the network endpoint. For remote access,
use an existing LAN device as a Tailscale subnet router if available.
Keep the PiShock on normal LAN firmware and check remote `/status` through
that router. Limit the route and tailnet policy to the devices that need
access. Native MicroLink remains an experimental path and requires its
own hardware validation. No subnet router is provisioned by this repo.
