# AI Agent Control (ESPClaw integration)

Lets an LLM agent decide the button presses for UARTSwitchCon - and optionally show status text on an Xteink X4's e-paper display - using [ESPClaw](https://github.com/Seeed-Projects/espclaw), a $5-chip AI agent firmware (ReAct tool-calling loop, runs directly on ESP32-C3/S3, no server needed) as the brain.

```
LLM (Claude/GPT/etc, via ESPClaw's agent loop)
    │  tool calls: switch_press_button / switch_move_dpad / switch_move_stick / x4_show_text
    ▼
ESP32-C3 or -S3 running ESPClaw + this patch
    │  wired UART (19200 baud, UARTSwitchCon wire protocol)     │  e-paper SPI (X4 only)
    ▼                                                            ▼
ESP32-WROOM-32D running ../ESP32 (unmodified)                Xteink X4 display
    │  Bluetooth Classic HID
    ▼
Nintendo Switch
```

This is a different front end than [`../ESP32-C3-Bridge`](../ESP32-C3-Bridge/) (which serves a human-operated web page). Both talk to the WROOM-32D over the same UART protocol and can coexist on separate boards - use whichever front end fits what's actually deciding the button presses: a person (`ESP32-C3-Bridge`) or an LLM (this one).

## Why ESPClaw specifically

ESPClaw already ships everything an on-device agent needs - WiFi, an LLM tool-calling loop (Anthropic/OpenAI/OpenRouter/Ollama/custom), and a clean `tool_*.c` registration pattern (see `main/tool/tool_gpio.c` in their repo) - and, unlike the original [mimiclaw](https://github.com/memovai/mimiclaw) project it's derived from, it **officially supports ESP32-C3** (`sdkconfig.defaults.xiao_esp32c3` / `sdkconfig.defaults.esp32c3` in their repo), not just ESP32-S3. That means the same C3 board (e.g. a Seeed XIAO ESP32C3, or a Xteink X4) can run the whole agent, the UART link to the WROOM-32D, *and* drive the X4's own display - no third board required.

This patch adds six new tools to ESPClaw's registry:

| Tool | What it does |
|---|---|
| `switch_press_button` | Tap a named button (`A`,`B`,`X`,`Y`,`L`,`R`,`ZL`,`ZR`,`MINUS`,`PLUS`,`LCLICK`,`RCLICK`,`HOME`,`CAPTURE`,`SL`,`SR`) - press, hold `hold_ms`, release. |
| `switch_move_dpad` | Push a D-pad direction, hold, release back to center. |
| `switch_move_stick` | Push the left stick toward `(x, y)` (-100..100 each), hold, re-center. |
| `switch_link_status` | Report whether the UART link to the WROOM-32D is synced and ACKing. |
| `x4_show_text` | Show up to 6 lines of status text in a banner on the Xteink X4's e-paper display (`\n`-separated). ~0.6s partial refresh. |
| `x4_clear_display` | Full-screen white clear with a full refresh (~1.6s) - use before a completely different screen to avoid ghosting. |

The switch tools call into a new `hal_uart_switch` module that implements the exact same handshake/packet/CRC8 wire protocol as `../AVR/source/firmware/utils/client.py` and `../ESP32-C3-Bridge` - so it talks to an unmodified `../ESP32` WROOM-32D firmware without any changes on that side. The display tools call `hal_epd_x4`, a from-scratch ESP-IDF port of the SSD1677 command sequence from [ZinggJM/GxEPD2](https://github.com/ZinggJM/GxEPD2)'s `GxEPD2_426_GDEQ0426T82` class (same panel; GxEPD2 is Arduino-only, so this re-expresses the same commands over native ESP-IDF SPI) plus a built-in 5x7 bitmap font (verbatim from [Adafruit-GFX-Library](https://github.com/adafruit/Adafruit-GFX-Library), BSD-licensed, see `files/main/hal/font5x7.h` for the notice) - no Arduino/GxEPD2/Adafruit_GFX dependency pulled in.

**The display tools are specific to the Xteink X4's hardware** (SPI pins are hardwired in `hal_epd_x4.c`, not user-configurable) - they're a no-op-safe failure on any other board (`hal_epd_x4_init()` just logs a warning if the SPI/GPIO setup doesn't take). The switch tools work on any board with a spare UART.

## Applying this to ESPClaw

The patch is built against ESPClaw commit `49b5bd84bdfe87175996524f4ba6320a17483f36` (2026-03-14). It only adds new files and appends new blocks to existing ones (no deletions), so it should apply cleanly to nearby commits too.

```sh
git clone https://github.com/Seeed-Projects/espclaw
cd espclaw
git apply /path/to/UARTSwitchCon/espclaw-agent/espclaw-switchcon-tools.patch
```

If `git apply` complains about drift (ESPClaw has moved on since the commit above), copy the files by hand from `files/` in this folder into the matching paths in your ESPClaw checkout, then apply the small edits described below to the four existing files it touches:

- **`main/tool/tool_registry.c`** - add `#include "tool_switch.c"` and `#include "tool_x4_display.c"` alongside the other `tool_*.c` includes.
- **`main/tool/builtin_tools.def`** - add the six `TOOL_ENTRY(...)` blocks (copy from the patch) anywhere in the table.
- **`main/Kconfig.projbuild`** - add the `menu "Switch Controller Link"` block (copy from the patch) inside the top-level `menu "ESPClaw Configuration"`. (The display tools don't need Kconfig entries - their pins are fixed.)
- **`main/main.c`** - `#include "hal/hal_uart_switch.h"` + `#include "hal/hal_epd_x4.h"`, and call `hal_uart_switch_init()` and `hal_epd_x4_init()` right after `hal_gpio_init()`.

If you only want the switch tools (no display), skip `hal_epd_x4.*`, `font5x7.h`, `tool_x4_display.c`, and their `builtin_tools.def`/`tool_registry.c`/`main.c` lines.

## Wiring

**Switch link** (same as `../ESP32-C3-Bridge`): wire the C3/S3 board's UART TX/RX + GND directly to the WROOM-32D's UART2 pins (GPIO19 TX / GPIO26 RX - change `UART_NUM`/pin defines in `../ESP32/source/firmware/main/main.c` from the default UART0), not the WROOM-32D's flashing/console UART0.

**On the Xteink X4 specifically, the pin budget is tight** once the display is also in the picture. Cross-checking a working community sample ([CidVonHighwind/xteink-x4-sample](https://github.com/CidVonHighwind/xteink-x4-sample)) against a reverse-engineered schematic ([sunwoods/Xteink-X4](https://github.com/sunwoods/Xteink-X4)) gives this accounting:

| Pins | Used for |
|---|---|
| GPIO4, 5, 6, 8, 10, 21 | e-paper display (DC, RST, BUSY, SCLK, MOSI, CS) - hardwired in `hal_epd_x4.c`, don't reuse these |
| GPIO0, 1, 2, 3 | battery ADC, buttons |
| GPIO7, 12 | SD card (MISO, CS) |
| GPIO18, 19 | native USB (flashing/console) |

That leaves **GPIO9 as the only clearly-unclaimed pin** - and it's the boot-mode strapping pin. The Kconfig defaults use it as TX only (an output the C3 itself drives after boot completes, which is boot-safe since the chip's internal pull-up holds it in the "normal boot" state during the strapping-sample window before your code runs) paired with **GPIO7 for RX, which sacrifices the SD card slot**. If you don't use the SD card, this is a reasonable trade; if you do, free up a different pair of pins and reconfigure `ESPCLAW_SWITCH_UART_TX_PIN`/`ESPCLAW_SWITCH_UART_RX_PIN` via `idf.py menuconfig`. Confirm the board still boots normally with the wire connected before relying on it - I haven't been able to test this on real hardware, only cross-check it against schematics and a working sample.

**On a different board**, wire TX→RX/RX→TX/GND to any two free UART-capable GPIOs and set the Kconfig options to match.

## Building

```sh
idf.py set-target esp32c3   # or esp32s3
idf.py menuconfig           # set LLM backend/API key under "ESPClaw Configuration",
                             # and UART pins under "Switch Controller Link"
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Then talk to it through whatever channel you enabled (Telegram, serial CLI, etc. - see ESPClaw's own README) and ask it to play. It'll call `switch_press_button`/`switch_move_dpad`/`switch_move_stick`/`x4_show_text` on its own as part of its normal tool-use loop, the same way it'd call `gpio_write` or `web_search`.

## Safety notes

- `hold_ms` is clamped to `ESPCLAW_SWITCH_MAX_HOLD_MS` (default 5000ms) so a single tool call can't block the agent loop indefinitely.
- The right stick isn't exposed - it's always sent centered, which the WROOM-32D firmware's Joy-Con-L simplification logic already treats as "no input" and falls back to D-pad/left-stick, matching `../ESP32-C3-Bridge`'s behavior.
- `x4_show_text` allocates a transient buffer sized to its banner region (800x200px / 8 = 20000 bytes) per call, freed immediately after. On a PSRAM-less C3 that's a real chunk of the ~400KB SRAM budget - if you see allocation failures, shrink `X4_BANNER_H` in `tool_x4_display.c` or call it less frequently alongside other memory-heavy tools.
- The display driver is a faithful ports of GxEPD2's proven command sequence and pin mapping, not a reverse-engineered-from-scratch one, but it's still untested on real hardware by me - e-paper bring-up is fiddly (timing, refresh artifacts). Validate `x4_clear_display` and a short `x4_show_text` call first before relying on it.
- Give the agent's persona/system prompt explicit context about what game/situation it's controlling - without that, tool calls alone don't tell the LLM *what* it's looking at or *why* to press anything or what to show. This patch only wires up the actuator/display side; the "AI plays a game" loop (feeding it screen state, deciding strategy) is on you to build via ESPClaw's other tools/channels or a companion app.
