# AI Agent Control (ESPClaw integration)

Lets an LLM agent decide the button presses for UARTSwitchCon, using [ESPClaw](https://github.com/Seeed-Projects/espclaw) - a $5-chip AI agent firmware (ReAct tool-calling loop, runs directly on ESP32-C3/S3, no server needed) - as the brain.

```
LLM (Claude/GPT/etc, via ESPClaw's agent loop)
    │  tool calls: switch_press_button / switch_move_dpad / switch_move_stick
    ▼
ESP32-C3 or -S3 running ESPClaw + this patch
    │  wired UART (19200 baud, UARTSwitchCon wire protocol)
    ▼
ESP32-WROOM-32D running ../ESP32 (unmodified)
    │  Bluetooth Classic HID
    ▼
Nintendo Switch
```

This is a different front end than [`../ESP32-C3-Bridge`](../ESP32-C3-Bridge/) (which serves a human-operated web page). Both talk to the WROOM-32D over the same UART protocol and can coexist on separate boards - use whichever front end fits what's actually deciding the button presses: a person (`ESP32-C3-Bridge`) or an LLM (this one).

## Why ESPClaw specifically

ESPClaw already ships everything an on-device agent needs - WiFi, an LLM tool-calling loop (Anthropic/OpenAI/OpenRouter/Ollama/custom), and a clean `tool_*.c` registration pattern (see `main/tool/tool_gpio.c` in their repo) - and, unlike the original [mimiclaw](https://github.com/memovai/mimiclaw) project it's derived from, it **officially supports ESP32-C3** (`sdkconfig.defaults.xiao_esp32c3` / `sdkconfig.defaults.esp32c3` in their repo), not just ESP32-S3. That means the same C3 board (e.g. a Seeed XIAO ESP32C3, or a Xteink X4 if you can get at its GPIOs) can run the whole agent *and* the UART link to the WROOM-32D - no third board required.

This patch adds four new tools to ESPClaw's registry:

| Tool | What it does |
|---|---|
| `switch_press_button` | Tap a named button (`A`,`B`,`X`,`Y`,`L`,`R`,`ZL`,`ZR`,`MINUS`,`PLUS`,`LCLICK`,`RCLICK`,`HOME`,`CAPTURE`,`SL`,`SR`) - press, hold `hold_ms`, release. |
| `switch_move_dpad` | Push a D-pad direction, hold, release back to center. |
| `switch_move_stick` | Push the left stick toward `(x, y)` (-100..100 each), hold, re-center. |
| `switch_link_status` | Report whether the UART link to the WROOM-32D is synced and ACKing. |

All four call into a new `hal_uart_switch` module that implements the exact same handshake/packet/CRC8 wire protocol as `../AVR/source/firmware/utils/client.py` and `../ESP32-C3-Bridge` - so it talks to an unmodified `../ESP32` WROOM-32D firmware without any changes on that side.

## Applying this to ESPClaw

The patch is built against ESPClaw commit `49b5bd84bdfe87175996524f4ba6320a17483f36` (2026-03-14). It only adds new files and appends new blocks to existing ones (no deletions), so it should apply cleanly to nearby commits too.

```sh
git clone https://github.com/Seeed-Projects/espclaw
cd espclaw
git apply /path/to/UARTSwitchCon/espclaw-agent/espclaw-switch-tool.patch
```

If `git apply` complains about drift (ESPClaw has moved on since the commit above), copy the three new files by hand from `files/` in this folder into the matching paths in your ESPClaw checkout, then apply the small edits described below to the four existing files it touches:

- **`main/tool/tool_registry.c`** - add `#include "tool_switch.c"` alongside the other `tool_*.c` includes.
- **`main/tool/builtin_tools.def`** - add the four `TOOL_ENTRY(...)` blocks (copy from the patch) anywhere in the table.
- **`main/Kconfig.projbuild`** - add the `menu "Switch Controller Link"` block (copy from the patch) inside the top-level `menu "ESPClaw Configuration"`.
- **`main/main.c`** - `#include "hal/hal_uart_switch.h"` and call `hal_uart_switch_init()` right after `hal_gpio_init()`.

## Wiring

Same as `../ESP32-C3-Bridge`: wire the C3 (or S3) board's UART TX/RX + GND directly to the WROOM-32D's UART2 pins (GPIO19 TX / GPIO26 RX - change `UART_NUM`/pin defines in `../ESP32/source/firmware/main/main.c` from the default UART0), not the WROOM-32D's flashing/console UART0. Defaults for this patch's side are GPIO4 (TX) / GPIO5 (RX) on UART1 - reconfigure via `idf.py menuconfig` under "Switch Controller Link" to match whatever's actually broken out on your board (see `../ESP32-C3-Bridge/README.md` for the Xteink X4-specific caveat about needing to solder to test pads).

## Building

```sh
idf.py set-target esp32c3   # or esp32s3
idf.py menuconfig           # set LLM backend/API key under "ESPClaw Configuration",
                             # and UART pins under "Switch Controller Link"
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Then talk to it through whatever channel you enabled (Telegram, serial CLI, etc. - see ESPClaw's own README) and ask it to play. It'll call `switch_press_button`/`switch_move_dpad`/`switch_move_stick` on its own as part of its normal tool-use loop, the same way it'd call `gpio_write` or `web_search`.

## Safety notes

- `hold_ms` is clamped to `ESPCLAW_SWITCH_MAX_HOLD_MS` (default 5000ms) so a single tool call can't block the agent loop indefinitely.
- The right stick isn't exposed - it's always sent centered, which the WROOM-32D firmware's Joy-Con-L simplification logic already treats as "no input" and falls back to D-pad/left-stick, matching `../ESP32-C3-Bridge`'s behavior.
- Give the agent's persona/system prompt explicit context about what game/situation it's controlling - without that, tool calls alone don't tell the LLM *what* it's looking at or *why* to press anything. This patch only wires up the actuator side; the "AI plays a game" loop (feeding it screen state, deciding strategy) is on you to build via ESPClaw's other tools/channels or a companion app.
