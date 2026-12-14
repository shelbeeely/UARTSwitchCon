# Build a PiShock ESP-NOW remote for Xteink X4

Use this as an implementation prompt in my Xteink X4 firmware repository.

```text
Build an e-ink PiShock remote targeting my Xteink X4. Start by inspecting
the repository's supported X4 board definitions, display refresh APIs,
physical buttons, SD support, and power management. Reuse them. Read
ESPNOW_REMOTE_PROTOCOL.md and API.md from shelbeeely/UARTSwitchCon's
pishock-espnow-discovery branch. Implement the wire format exactly.
The PiShock pairing and command handlers must be available for an
end-to-end test. Verify capability discovery before enabling controls.

The normal path must use ESP-NOW only. Start the station interface
without joining an AP. Scan locally allowed 2.4 GHz channels for USCN
beacons. Show MAC, channel, and RSSI, remembering the last working
channel. Pair using the PiShock's one-time provisioning workflow and
encrypted unicast with application frame authentication. Save the
peer identity and keys in protected local storage. Never print keys.
A captured beacon is only a discovery hint.

Create a physical-button UI with Dashboard, Cheats, Controller,
Settings, and Firmware views. Use a fast partial refresh for moving
the highlight and a full refresh after page changes or to clear
ghosting. Use the existing display and button abstractions. Suspend
the radio when idle where that doesn't conflict with receiving an
active reply. On wake, recheck device status before enabling actions.

Cheats is the default view. Choose Vice City or San Andreas, then
browse or search its delimited catalog and pin favorites. Cache
downloaded catalogs locally so browsing does not require the PiShock
to be awake. Show the name and complete button sequence before running.
For built-in cheats, derive the 16-byte reference from the raw catalog
record exactly as specified by ESPNOW_REMOTE_PROTOCOL.md. Cache the game
ID and reference with each favorite. Send opcode 0x18 with the game ID
and reference, letting PiShock resolve the current cheat and handle timing.
If PiShock returns 404, refresh and ask the user to reselect. Reserve 0x11
for explicitly selected custom sequences. Map Back to cancel when
a sequence is active. Show queued, playing, complete, offline, and
unknown outcome based on acknowledged responses and device status.
Never claim the game activated a cheat solely from device feedback.

Expose supported operations by reading the capability response and
querying status. Provide optional manual button actions, Switch
pairing, Steam Controller pairing/diagnostics and relevant settings,
and Wi-Fi and Tailscale controls if advertised. Have a separate
Firmware view to select a trusted OpenSwitchPad.bin from SD, hash it
incrementally, stream it in acknowledged chunks, then verify the new
version after reconnect. Ask before updating, rebooting, confirming
a trial, or rolling back. Provide clear status when permissions are
missing or a command is unsupported. Keep device management available
only through the established authenticated protocol.

Separate the radio, protocol codec, session/reliability, catalog
decoder, and UI. Leave Wi-Fi credentials unset on the X4. Test codec
boundaries, golden frames, bad tags, fragmented payloads, duplicate
and lost ACKs, channel changes, and power loss during OTA. Verify on
hardware with the X4 off the home Wi-Fi and both PiShock Bluetooth
links active. Build the X4 firmware, document flashing and pairing,
and distinguish tested functionality from pending interoperability.
```
