# MRStar Lab — PadPatch-compatible ESP32 diagnostic prototype

Target: original ESP32-WROOM-32 / PiShock 2023. This application replaces the running PadPatch application, not the LED bar firmware. No control of PiShock's shock/RF output is implemented. Disconnect any attached stimulation hardware before repurposing the board.

## Build

ESP-IDF v5.5.2, target esp32. Run `idf.py build` from this directory after activating the ESP-IDF environment. The project identity is intentionally OpenSwitchPad and version pishock-ota-mrlab-01 to satisfy PadPatch's current OTA metadata checks. Partition layout matches PadPatch exactly. **Only upload build/OpenSwitchPad.bin**, not a merged flash image or bootloader. Known slot maximum is 0x1c0000 (1,835,008 bytes). Keep a copy of the currently installed PadPatch app and USB recovery installer before installing. Do not erase NVS.

## Install and access

PadPatch Device → Updates → Firmware updates → choose app-only binary. Reboot, join Wi-Fi AP MRStar-Lab (password MRStarLab2026) and open http://192.168.4.1. The new firmware intentionally uses an AP only and RAM Wi-Fi storage; it does not replace your saved PadPatch Wi-Fi credentials. Use on a trusted local network. Don't upload a second ESP32 image over the old slot if you want to retain rollback. The original PadPatch disabled automatic rollback, so if the new UI fails to come up, use the existing USB recovery process.

## Workflow

1. Force stop official MR Star app and disconnect other BLE clients. Turn on LED bar. The board automatically scans and connects to the fixed target. Find & connect resumes automatic reconnect after a manual Disconnect.
2. Wait for full GATT discovery. Tap Identify chipset, then repeat after a few seconds if unavailable. The NimBLE remote version API depends on SDK support; this prototype does not inject raw HCI commands.
3. Subscribe via FFF4 value handle shown in the discovery log. You may also subscribe to the OTA notification characteristic and read readable standard attributes; no LED OTA commands are sent.
4. Test known color and audio commands. Use packet editor only with deliberately selected lighting frames. It enforces BC/opcode/length/payload/55 and ATT MTU; unknown valid frames may still have undesirable effects. Begin with low brightness using the original app before testing. No automatic fuzzing or firmware writes to the bar.
5. Export the capture and share it. Compare behavior with actual visual output — successful GATT writes do not establish pixel addressing.
6. Restore previous firmware from the UI. This selects the compatible inactive app slot, then reboots. If unavailable, USB recovery is required.

## Limitations

Source prototype: firmware must be compiled and hardware validated. No proven pixel-addressing opcode, firmware dump, or safe LED OTA method yet. The color picker sends hue/saturation only (not HSV brightness). Native audio effects are stock controller presets, not custom FFT. GATT discovery is bounded to 16 services and 48 characteristics, sufficient for the observed device. Target address is fixed to FF:24:03:18:43:CB, with address type learned from advertisements. No internet required or cloud requests. Logs are RAM-only, bounded; download before reboot. Restore does not erase NVS.

The original ESP32 app identity is retained solely for compatibility with the user's own existing updater. It does not implement the PadPatch controller function while running.

## v0.2 capture and pixel test

Automatic GATT collection reads all advertised readable characteristics, attempts every discovered descriptor read, and subscribes to every discovered notify/indicate CCCD, logging ATT errors rather than guessing values. The fixed target is auto-connected. HCI transmit/receive wrapper traces controller traffic with a nonblocking queue where supported by the controller transport; unrelated advertising reports are excluded from raw HCI logging. This is neither an RF sniffer nor a flash dump. Queue losses and ring gaps are explicitly reported. ESP32 capture is a 32 KiB RAM ring; the open web page accumulates up to 2 MB of captured data. Export before closing the page or resetting. Web Share is attempted where supported; on insecure HTTP, the fallback is a downloadable report that can be shared from Android Files. No upload to external services.

Pixel test varies the two bytes always zero in the stock 04 color packet as a **hypothesis**, not a discovered protocol. Select base and byte order, start with 2 LEDs at 20% requested brightness, then choose the actual LED count (2–120). Hue is distributed around the color wheel. All commands and acknowledgements are logged, and the user can record observed physical behavior. No random/opcode sweep, no firmware writes to the LED bar. BLE acknowledgements don't prove individual addressing. Abort if behavior is abnormal. To upgrade from v0.1, restore the previous PadPatch slot, then upload the v0.2 app from PadPatch.

## v0.3 LED count and OTA discovery

- Open **Find the physical LED count**. Select an index byte order in the existing experiment panel. Guided mode waits for a visual response after each acknowledged write; select "New LED lit" only if a different physical LED changed. Retry toggles red/green at the same candidate. Three misses end a guided run; a subsequent success after earlier misses makes a contiguous count inconclusive. Whole strip/same LED stops the test. Auto dwell is 1–3 seconds in the GUI and reports only attempted indices. Max 240. Stop is available in both modes.
- Select **Query OTA info**. The matching normal application OTA profile's informational opcode 02 is sent to discovered FF02; FF03 notifications are recorded. On the reference SDK, a success response begins with status 0, then 6 address bytes and a boot-version string. This is not necessarily the application firmware version.
- No LED flash erase, mode-switch, authentication attempts, or firmware writes are performed. This is not a firmware backup mechanism.
- Custom target firmware plan: establish exact SoC, OTA boot version, flash bank layout, application load address, hardware LED pin and pixel type/order; obtain a stock image and recovery path; compile a minimal target-specific boot-compatible application with OTA retained; then test low-brightness pixel output. Never send ESP32 binaries to the PhyPlus LED bar. The official PHY62XX SDK 3.x supports PHY6222/PHY6252; 2.x supports PHY6212. A single-bank device may lose the old application when updated.
- Sources: https://en.phyplusinc.com/support/5.html ; https://en.phyplusinc.com/support/6.html ; https://github.com/sullivan986/phy6252-SDK/tree/main/components/profiles/ota_app ; https://github.com/pvvx/PHY62x2 .


## v0.4 TV and game sync
The ESP32 now bridges stock color/brightness commands to local PC and Hyperion
companions. See [setup guide](companions/README.md). No target firmware changes.
Diagnostic features remain available when sync is disabled.

## Windows lightbar output and camera dashboard
The companion now exposes a virtual DS4 to compatible PC games, mirrors real
lightbar output, and adds a browser camera TV-sync dashboard with source
selection. Uses the existing v0.4 LAN API; no new ESP32 image is needed.
See [companion setup](companions/README.md).
