# PiShock ESP-NOW Remote Protocol v1

This is the implementation contract for PiShock and Xteink X4. The current
PiShock discovery beacon is implemented. Pairing and command transport
described below require firmware on both devices.

## Discovery and pairing

1. The X4 scans the locally permitted 2.4 GHz channels for the existing
   10-byte `USCN` beacon. Use the receive metadata's source MAC, not the
   beacon contents, to identify the candidate. Show the address and channel
   and let the user choose a candidate. Once paired, prefer the saved channel
   and rescan on failure. The X4 can run Wi-Fi in station mode without
   associating with an access point. The PiShock follows the home access
   point's channel when connected.
2. In a trusted local PiShock dashboard session, the owner opens Add remote
   and enters the X4 station MAC. Generate a fresh 128-bit pairing secret
   with the ESP hardware RNG and show it as 32 hex digits. Enter it on the
   X4, or import it from an explicitly selected provisioning file. Never
   send that secret in an ESP-NOW frame. Keep a pending pairing for five
   minutes. It becomes saved only after an authenticated handshake with that
   MAC. Allow revocation by MAC from the dashboard and a Forget action on
   the X4. Never include secrets in logs, beacons, or status.
3. Derive independent keys with HKDF-SHA-256, using the 16 raw secret bytes
   as IKM, empty salt, and these ASCII info labels: `USCR1 espnow lmk`
   (16 bytes) and `USCR1 frame mac` (32 bytes). Each device registers the
   other MAC as an encrypted unicast peer using the derived LMK and the
   current channel. Configure a non-default local ESP-NOW PMK. Use
   HMAC-SHA-256 on every protocol frame as an application-level check.
   Match configured source and destination MAC before processing a command.
4. The X4 sends HELLO with a fresh 16-byte client nonce as its body and a
   zero session ID and request ID. The PiShock replies HELLO_ACK with
   the client nonce followed by a fresh 16-byte server nonce. The session
   ID is the first eight bytes of HMAC-SHA-256 over the ASCII label
   `USCR1 session` followed by the client nonce and server nonce, in that
   order. The first authenticated command proves receipt of HELLO_ACK.
   A repeated HELLO with the same client's nonce should replay its ACK
   while that handshake is pending. Other pending handshakes must not
   invalidate an active session. Expire idle sessions after five minutes;
   a reboot clears sessions. Session IDs and nonces are opaque bytes.

## Frame format

All integer fields use little-endian unless they are opaque byte arrays.
Use at most 250 bytes to support ESP-NOW v1-size payloads. Never cast a receive
buffer to a C struct. Check lengths before making any reads.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | ASCII `USCR` |
| 4 | 1 | Version, 1 |
| 5 | 1 | Kind: HELLO 1, HELLO_ACK 2, REQUEST 3, RESPONSE 4, ACK 5 |
| 6 | 8 | Session ID |
| 14 | 4 | Request ID, monotonically increasing from 1 per session |
| 18 | 2 | Fragment index, zero-based |
| 20 | 2 | Fragment count, at least 1 |
| 22 | 2 | Payload length, 0–210 bytes |
| 24 | N | Payload |
| 24 + N | 16 | First 16 bytes of HMAC-SHA-256 using the frame MAC key |

HMAC input is sender MAC (6 raw bytes), receiver MAC (6 raw bytes), then
all header and payload bytes in wire order. Verify the tag in constant time.
HELLO, HELLO_ACK, and ACK are single-fragment control frames. For ACK,
copy the acknowledged frame's session ID, request ID, fragment index and
count, and send a one-byte body containing the acknowledged kind. Use
fragment count and index validation from the original transfer for ACK.

## Reliable exchange

- One request at a time per X4. Each REQUEST and RESPONSE fragment needs
  its own ACK. Send the next fragment only after the matching ACK. Start
  with a 350 ms ACK timeout, retry the identical frame up to three times,
  and back off between retries. An ESP-NOW send callback does not confirm
  that the application accepted a command.
- A repeated fragment receives an ACK again and is not appended twice.
  For repeated requests, replay the cached final result. Never execute
  a mutation twice for a session/request ID. Reject older IDs outside the
  reply cache. Commands interrupted by reboot have unknown outcome until
  checked through status. Never blindly retry a mutation in a new session.
- Reassemble bounded messages up to 8 KiB, with a 10-second inactivity
  deadline. Use separate page or chunk operations for larger payloads.
  The receive callback copies validated-size frames to a bounded queue;
  dispatch and flash writes run outside the Wi-Fi callback.
- After acknowledging the final request fragment, the responder sends
  the application response. Do not reboot for OTA or rollback until the
  final response is acknowledged or a bounded wait expires.

## Commands

A REQUEST starts with a one-byte opcode followed by opcode-specific bytes.
A RESPONSE starts with the same opcode, a two-byte HTTP-style status,
then the payload. Use 200 for success, 400 for invalid input, 403 for policy
denial, 404 for unavailable data, and 409 for busy or stale state.
A success for sequence playback means accepted, not that the game activated
its cheat. Use the same validators and controller actions as the HTTP API.

| Opcode | Request body | Result |
| --- | --- | --- |
| 0x01 | Empty | UTF-8 JSON capability list including protocol version and supported commands |
| 0x02 | Empty | UTF-8 JSON device status, same public fields as HTTP status |
| 0x03 | One-byte game (1 Vice City, 2 San Andreas), 32-bit file offset | Up to 1,024 raw UTF-8 catalog bytes. Short page marks EOF. |
| 0x10 | Existing 3- or 7-byte HTTP input frame | Accepted controller state |
| 0x11 | Existing sequence payload, up to 5,120 bytes | Schedule a custom sequence, using the same timing limits as HTTP |
| 0x12 | Empty | Cancel playback and release remote input |
| 0x13 | Existing Steam command bytes | Same result or binary data as HTTP Steam command |
| 0x14 | Empty | Start Switch pairing |
| 0x15 | Existing HTTP Wi-Fi configuration bytes | Save Wi-Fi, then apply after response. Link may change channels. |
| 0x16 | ASCII 0 or 1 | Disable or enable Tailscale |
| 0x17 | Empty | Tailnet status with private sign-in URL omitted |
| 0x18 | One-byte game followed by a 16-byte cheat reference | Run a catalog cheat on the PiShock |
| 0x20 | 32-bit binary length and 32-byte SHA-256 digest | Allocate inactive OTA slot and return an opaque eight-byte upload ID |
| 0x21 | Upload ID, 32-bit byte offset, up to 1,024 binary bytes | Next accepted offset as a 32-bit integer |
| 0x22 | Upload ID | Verify full digest and firmware image, mark trial boot and reboot |
| 0x23 | Upload ID | Abort upload and release its slot writer |
| 0x24 | Empty | Confirm OTA trial |
| 0x25 | Empty | Roll back to previous compatible slot |

### Catalog references

Opcode 0x18 is the normal command for built-in cheats. Its 18-byte
application request is the opcode, one game byte, and one 16-byte
reference. The ESP-NOW frame adds the existing session and authentication
fields. Compute the reference as the first 16 bytes of SHA-256 over
ASCII `USCR1 cheat`, one zero byte, the game byte (1 or 2), and the
exact UTF-8 bytes of the catalog record served by 0x03. A record is a
nonblank line of the raw catalog without its LF delimiter or the CR in
CRLF. For an unterminated last line, use all its bytes. Do not trim,
normalize, or hash display text. Reassemble catalog pages before parsing
lines or decoding UTF-8. Save the game and reference for each favorite.

The PiShock resolves the reference against its current catalog, parses
the record using the same button and timing rules as the dashboard, and
schedules the sequence through the existing playback engine. A reference
survives reordering and unrelated catalog edits. Editing that record
changes its reference. Return 404 if the reference is absent and 409
if playback is busy. The X4 refreshes the catalog on 404 and asks the
user to reselect. Never automatically substitute a similarly named cheat
or fall back to the cached button sequence. Opcode 0x11 remains available
for custom sequences that have no PiShock catalog entry.

Provision remotes with explicit owner-controlled permissions for gameplay,
settings, and firmware. Default to gameplay access. Apply permissions to
individual Steam subcommands as appropriate, and require firmware permission
for every OTA command. Lock the inactive partition against concurrent HTTP
or ESP-NOW updates, enforce contiguous offsets, verify the SHA-256 and
image metadata, and reuse the existing trial/confirm flow. An upload ID is
bound to its authenticated remote and expires on reboot or inactivity.
Re-send of an accepted chunk with the same request ID replays its result
without rewriting flash. Never return a firmware digest, secret, or command
success merely from receiving a radio ACK.

## First interoperability test

Validate a pairing, read device status, download a catalog, trigger a known
single-player cheat by reference with 0x18, and query status after the sequence finishes.
Run the X4 without joining an access point. Repeat with a lost ACK and
confirm one playback. Then test revocation, channel change, both Bluetooth
links, and OTA rollback. Until those results exist, report the feature as
experimental.
