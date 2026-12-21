# MR Star replacement application — portable prototype, not a flash image

This original C99 module implements real independent pixel control for a future
replacement application. It is hardware-agnostic and has no flash operations.
The `mr_show` adapter is intentionally unimplemented until the actual LED data pin,
LED timing/type, color order and chip SDK are identified. Initial brightness is
32/255, capped at 64/255 during bring-up. LED count is provided by the board
configuration, not guessed or claimed to be automatically detectable.

Wire protocol (new, not the existing MR Star protocol): each packet starts with
A7, opcode, sequence. Index/offset is little-endian, pixel bytes are RGB.
Response: A7, opcode, sequence, status, optional info payload.

| Opcode | Data |
| --- | --- |
| 01 | None: query protocol version, configured count, brightness |
| 02 | Brightness byte, 0–64 |
| 03 | Index LE16, RGB |
| 04 | Frame ID, begin complete frame |
| 05 | Frame ID, offset LE16, 1–4 RGB triples |
| 06 | Frame ID, commit complete frame |
| 07 | None: clear |

Chunks stay invisible until a complete frame is committed. This supports a
phone/ESP32-generated FFT or effects frame without assuming continuous writes.
The intended BLE adapter accepts only one central and serializes commands.
The target has not been confirmed to support this module until replacement
firmware is compiled and installed.

Host test:
`cc -std=c99 -Wall -Wextra -Werror pixel_core.c test_pixel_core.c -o /tmp/mr-test && /tmp/mr-test`

Before producing a flashable image: obtain the OTA boot version, identify the
SoC and supported SDK, determine flash layout and image format, determine the
LED GPIO and electrical protocol, and establish a recovery path. Preserve the
existing OTA bootloader; do not use a merged bootloader image or ESP32 binary.
