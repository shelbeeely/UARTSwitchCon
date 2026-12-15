# PadPatch local API v1

Use the PiShock hotspot address `http://192.168.4.1`, the LAN IP displayed
under **Setup**, or the device's advertised `.local` hostname. Apps can
discover the device using the mDNS service `_padpatch._tcp.local.` and
request `GET /api/v1` to discover the paths below. It returns
`api_version: 1`, `device: "pishock-2023"`, `controller: "switch-pro"`,
and the endpoints. Use the advertised hostname or actual IP as the HTTP Host.

The API listens on local HTTP and has no user authentication. Use it on a
trusted network. The management header is a request marker, not a password.
Write requests use raw binary bodies or an empty body where specified. Use
Content-Length for uploads. Responses are HTTP 200 on success or an HTTP error
with a message. A successful input request means that the PiShock accepted
the frame. The Switch and individual games provide their own feedback.

| Method and path | Behavior |
| --- | --- |
| `GET /api/v1` | API version and endpoint discovery |
| `GET /status` | JSON with LAN `ip`, mDNS `host`, saved-network flag `saved`, firmware `version`, live Switch connection `paired`, and sequence playback flag `sequence`, and Steam BLE connection state `steam` |
| `POST /input` | Replace controller input with a state frame. Cancels any running sequence |
| `POST /sequence` | Schedule timed frames on the PiShock |
| `POST /steam` | Pair the 2015 Steam Controller, test either trackpad, toggle rumble forwarding, or manage connection chimes |
| `POST /pair` | Enter pairing, or disconnect the current Switch so it can pair again. Empty body |
| `POST /wifi` | Save or forget a Wi-Fi network. The prior LAN connection may drop |
| `POST /update` | Write an OTA-capable PiShock app image, verify it, and reboot into it |
| `POST /keep-firmware` | Confirm the running OTA trial. Empty body |
| `POST /rollback` | Reboot into the previous compatible firmware slot. Empty body |

## Input frame

Send `Content-Type: application/octet-stream`. The preferred frame contains
seven unsigned bytes. A three-byte frame also works and centers both sticks.

| Byte | Meaning |
| --- | --- |
| 0 | Shared button mask. Bits 0–5 are Minus, Plus, L3, R3, Home, Capture |
| 1 | Face and shoulder mask. Bits 0–7 are Y, B, A, X, L, R, ZL, ZR |
| 2 | D-pad. 0 Up, 1 Up-right, 2 Right, 3 Down-right, 4 Down, 5 Down-left, 6 Left, 7 Up-left, 8 neutral |
| 3–6 | LX, LY, RX, RY. 0 is left/up, 128 is center, 255 is right/down |

The neutral frame is `00 00 08 80 80 80 80` in hexadecimal. Refresh held
inputs about every 100 ms and send neutral on release. The firmware clears
input after about 350 ms without a refresh.

## Management requests

Send `X-PadPatch: 1` with `/sequence`, `/pair`, `/steam`, `/wifi`, and `/update`.

- **Sequence:** Concatenate five-byte phases. Each phase contains the first
  three bytes of an input frame and a little-endian unsigned 16-bit duration in
  milliseconds. Sticks are centered. A phase lasts 35–5000 ms. The whole
  request is limited to 5120 bytes and 120 seconds. Begin with a brief neutral
  phase to give the Switch report loop time to start. Poll `/status` for
  playback state or send a neutral `/input` frame to stop.
- **Steam Controller.** Send one command byte. 0 scans for a controller in BLE pairing mode (optionally append the six Bluetooth address bytes in displayed order), 1 pulses the left pad, 2 pulses the right pad, 3 enables Switch rumble forwarding, and 4 disables it. Commands 5 and 6 preview the selected chime and restore the default. Commands 7 and 8 enable and disable playback on connection. Command 9 has a payload of up to 96 three-byte notes following the command byte. Each note contains a MIDI pitch (0 for rest, otherwise 24–107 (C1–B7)) and a little-endian duration (50–4000 ms). A mono payload plays on the left. For two pads, prefix the note data with byte 255 and a little-endian 16-bit left track byte count, then append the left track followed by the right track. Each track must have at least one pitched note, at most 96 notes, and a duration of at most 15 seconds. `/status` includes `steam_chime_auto` and `steam_chime_custom`. Command 38 accepts the same four tuning bytes as command 26 and queues an ascending C1–B7 sweep on the left pad, then on the right pad after a 500 ms pause. Each semitone lasts 160 ms. It uses the supplied gain and gap. The sweep is temporary.
- **Wi-Fi:** SSID byte length, password byte length, then their UTF-8 bytes.
  The SSID is at most 32 bytes. A password is empty for an open network or
  8–63 bytes. Send `00 00` to forget the saved network.
- **Firmware:** Send the OTA-enabled PiShock `PadPatch.bin` bytes. Use
  the app image from the same build as its manifest. A successful response
  precedes a reboot. Check `/status` after reconnect to confirm the installed version.

## Agent OTA workflow

OTA-capable UARTSwitchCon devices can install PadPatch using the existing
update page. The firmware keeps its internal OTA app identity, version
prefix, and manifest format so the installed updater accepts it.

1. Read `GET /api/v1` and `GET /status`. Verify that the device is
   `pishock-2023`. Record its current version. If a trial is pending, resolve
   it before uploading another image.
2. Use `PadPatch.bin` from a trusted PiShock build. The expected version
   is `pishock-ota-` followed by the 12-character revision from its manifest.
   Upload the app binary directly, with Content-Length. The installer ZIP,
   bootloader, and merged flash images are different files.
3. Poll status after reboot. Verify the expected version and check both
   Bluetooth connections. The new firmware stays selected across reboots
   without a confirmation deadline. If the upload response is lost, check
   status before retrying.
4. To restore the previous version, send an empty `POST /rollback` when
   `firmware_rollback` is true. Verify its version after reconnecting.

Current builds disable automatic rollback in the bootloader and confirm any
pending image early when upgrading from a build with rollback enabled.
`POST /keep-firmware` remains available for older clients. If a new image
cannot reach startup or serve the web UI, use the USB installer to recover.

All three OTA POSTs require `X-PadPatch: 1`. For example:

```sh
base=http://192.168.4.1
curl --fail --max-time 5 "$base/api/v1"
curl --fail --max-time 5 "$base/status"
curl --fail --max-time 180 -H 'X-PadPatch: 1' \
  -H 'Content-Type: application/octet-stream' \
  --data-binary @PadPatch.bin "$base/update"
# After reboot:
curl --fail --max-time 5 "$base/status"
```

For runtime memory diagnostics, `/status` includes `heap_internal_free`,
`heap_internal_largest`, and `heap_internal_minimum` in bytes.

## Example

With a Switch already connected, the following sends a timed A press and
release using only the Python standard library.

```python
import json
import struct
from urllib.request import Request, urlopen

base = "http://192.168.4.1"
with urlopen(base + "/api/v1", timeout=5) as response:
    api = json.load(response)
if api["api_version"] != 1:
    raise RuntimeError("Unsupported PiShock API version")

sequence = b"".join(
    struct.pack("<BBBH", 0, buttons, 8, duration)
    for buttons, duration in [(0, 150), (4, 100), (0, 100)]
)
request = Request(
    base + api["endpoints"]["sequence"],
    data=sequence,
    headers={"X-PadPatch": "1", "Content-Type": "application/octet-stream"},
)
with urlopen(request, timeout=5):
    pass
```

Steam Controller pairing diagnostics in `GET /status` include `steam_step`, `steam_issue`, `steam_advertisements` (reports received in the current or last scan), and `steam_rssi` (matched advertisement RSSI in dBm, or 127 before a match).

Command 10 sets the 20 button bindings in Steam report bit order (bits 0–18, then stick click at bit 22). Outputs 0–19 are unassigned, Y, B, A, X, L, R, ZL, ZR, Minus, Plus, L3, R3, Home, Capture, Up, Down, Right, Left, and trackpad-position D-pad (left trackpad click only). Command 11 restores defaults. The device stores the mapping in NVS. Status includes the mapping as hexadecimal bytes in `steam_map` and held inputs as a bitmask in `steam_pressed`.

Command 12 saves a Steam macro. Send a slot byte (0–3), a three-byte little-endian physical input mask in mapping order, and either 5–1000 bytes of normal sequence phases or a one-byte pad action. Pad actions are 1 to toggle the right pad between Right stick and Trackball camera, 2 to cycle left pad modes, and 3 to cycle right pad modes. Set bit 7 to trigger on a 350 ms hold. With bit 7 clear, actions 1–3 trigger on tap release. Action 4 enables Trackball camera only while the trigger is held. Action 5 toggles the left pad/stick swap and accepts bit 7 for hold-to-toggle. Command 28 sets the swap directly with a single byte (0 or 1). The live state is `steam_left_swapped`. A zero trigger mask with sequence phases creates a radial-menu-only binding. Status publishes the occupied slots as a bitmask in `steam_macro_slots` and lists saved macro actions in `steam_macro_actions` and current left/right modes in `steam_active_pads`. Command 13 deletes the slot named by its single payload byte. Status publishes the four trigger masks in `steam_macros`, with zero for an empty slot. A held trigger runs once until released.

Command 14 selects the active game profile. Send the profile ID as one byte
after the command. IDs are 0 for General, 1 for Vice City, 2 for San Andreas
Classic, and 3 for San Andreas Modern. `steam_profile` in status is the active
ID. Commands 10–13 edit the active profile. Profile selection, mappings and
macro bindings persist across reboot. The General profile uses the original
mapping and macro storage keys.

Steam command 15 saves three trackpad bytes (gain 25–200%, dead zone 0–35%,
invert 0–1). Command 16 saves a one-byte enabled-profile bitmask followed by
a three-byte little-endian physical chord. Command 17 exports the active
profile as a binary response with version byte 3, 20 map bytes, three
trackpad tuning bytes, three pad mode bytes, and four macro records. Each
record begins with a two-byte little-endian payload size and three-byte chord
followed by the same sequence or pad action payload as command 12.
Command 18 takes a target profile byte followed by the export data. Versions
1 and 2 remain importable. Version 1 omits the three pad mode bytes and both
older versions store only sequences. Restoring or copying activates the target.

Steam commands 19 and 20 forget or reconnect the remembered BLE controller.
Command 21 takes 0 (resume) or 1 (pause background reconnect). Command 22
saves left pad mode (click D-pad, touch D-pad, left stick, off, steering, radial macro menu), right pad mode
(right stick, trackball, touch D-pad, horizontal camera, off, edge spin, precision aim), and touch/click
strength (0–100). Command 23 saves global Switch rumble strength (0–100).

Steam command 24 starts a nearby BLE discovery scan. Discovery does not
connect to devices. Command 25 returns the most recent scan entries as
32-byte records. Each record contains six address bytes in displayed
order, one signed RSSI byte, and a 25-byte null-terminated name field.
The list is limited to 24 unique addresses.

Addressed Steam pairing (command 0 with a six-byte address) saves the target
for reconnect and can open a fresh discovery result directly. Status exposes
the saved address as `steam_saved_address`.

### Steam Controller hardware telemetry

`GET /status` includes `steam_telemetry`. The `chunks` bitmask identifies
received fields. Bits `0x10`, `0x20`, and `0x40` indicate the main button
flags, analog triggers (left/right, 0–255), and the optional extra flag bank.
Bits `0x80`, `0x100`, and `0x200` indicate left-stick, left-pad, and
right-pad X/Y. Bits `0x400`, `0x800`, and `0x1000` indicate raw signed
accelerometer X/Y/Z, gyro X/Y/Z, and quaternion W/X/Y/Z. Values for fields
that have not arrived are placeholders. The panel displays raw IMU counts.

`battery_percent` is set only by a valid standard Battery Level read, when
the connected controller exposes that characteristic. The Valve BLE status
layout observed on the 2015 controller supplies `battery_mv`. Either value
is `-1` when unavailable or stale. The Switch receives one of its standard
battery bands if a valid percentage is available.

Command 29 requests motion streams: 0 for off, 1 for raw accelerometer and
gyro, 2 for orientation. Command 30 sends the Steam logo brightness setting
with one byte in the range 0–100. Both commands require an active Valve link.

Command 31 saves San Andreas Modern gyro aim as two bytes. The first is
sensitivity (25–200 percent, or 0 to disable). The second is an inversion
mask (bit 0 horizontal, bit 1 vertical). Status returns `steam_gyro_aim`
in the same order. With this option enabled, the Modern profile requests
raw motion automatically and mixes it into the right stick only while
the left trigger is held above the soft-pull threshold.

### Controller quality-of-life controls

- Command 32 saves two bytes for maximum trackball coast (0–150 in units of
  10 ms) and a cue bitmask. Bits 0–4 control macro starts, profile changes via
  the controller shortcut, pad mode changes via macros, both links ready, and
  button presses. Status returns these bytes as `steam_qol`.
- Command 33 zeroes gyro aim using a fresh raw sample. Command 34 takes 0 or 1
  to turn muted input testing off or on. Testing expires after 60 seconds and
  is reported as `steam_input_test`.
- Command 36 takes slot index 0 or 1 to save the active output host, or 2 or 3
  to clear the corresponding slot. Command 37 selects 0 (any host), 1 or 2
  (saved slot). Slot selection restricts incoming connections and does not
  initiate one. Status shows saved and active addresses, selected slot,
  and the latest output authentication error or wrong-host rejection.

## Experimental native Tailscale

The experimental build adds a Tailscale toggle under **Device → Wi-Fi**.
Join home Wi-Fi, enable Tailscale, and follow the sign-in link on the local
dashboard. After enrollment, use the displayed numeric tailnet IPv4
address from your phone or agent. Keep access in your tailnet policy
limited to the clients that should be able to control and update the board.

API discovery advertises `tailnet`. Its GET response is plain text with
four newline-separated fields: enabled (0 or 1), state, numeric IPv4
address, and the sign-in URL. The last field is available via local Wi-Fi
only. POST an ASCII `1` or `0` with the management header to enable or
disable. The choice persists across reboot. Allow time for the tunnel to
reconnect after an OTA reboot before checking status. Use local Wi-Fi recovery if the tunnel fails to come back.

## ESP-NOW discovery

Enable **Device → Wi-Fi → ESP-NOW discovery** to advertise this PiShock to
nearby devices such as a custom Xteink X4. The toggle defaults to off after
a reboot. Wi-Fi-off phoneless play also stops discovery.

The PiShock sends an unencrypted, 10-byte broadcast about every three
seconds on its current 2.4 GHz Wi-Fi channel. Use the source MAC supplied
by ESP-NOW as the sender identifier. The receiver must listen on the
same channel. If the receiver is already associated with an access
point, its Wi-Fi channel follows that access point.

| Offset | Format |
| --- | --- |
| 0–3 | ASCII magic `USCN` |
| 4 | Protocol version, currently 1 |
| 5 | Wi-Fi primary channel |
| 6–9 | Home Wi-Fi IPv4 address, four octets in network order, all zero until connected |

Broadcast frames are public discovery hints and carry no cheats, input,
or management commands. An X4 on the same trusted LAN can use the
advertised IPv4 address with the local HTTP API above.

`GET /espnow` returns `enabled` and the latest send result. Send an ASCII
`1` or `0` to `POST /espnow` with the management header to toggle it.
An `ESP_OK` send result means the driver accepted the broadcast.

### Phoneless play and timed standby

Send an empty `POST /phoneless` to turn off Wi-Fi, the web server, Tailscale,
and ESP-NOW for the session. Steam BLE and Switch Classic Bluetooth stay active.
Use the management header `X-PadPatch: 1`.

Send the literal body `standby` to also allow deep sleep. This requires a saved
Steam Controller with auto-reconnect enabled and a confirmed firmware image.
The initial idle window is 75 seconds. A timer wakes the ESP32 after 10
seconds of deep sleep and gives Bluetooth at least 20 seconds to look for
the saved controller and accept a Switch connection. A live or connecting
controller link keeps the PiShock awake. If the first attempt misses the
controller, leave it advertising for the next scan window.

Press reset or power-cycle to restore web access. During phoneless play
`/status` is unavailable over Wi-Fi. The browser controller starts disabled
on each page load. Third-party clients can still send input to `POST /input`
while Wi-Fi is available.
