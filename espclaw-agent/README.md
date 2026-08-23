# AI Agent Control (ESPClaw integration)

Lets an LLM agent decide the button presses for UARTSwitchCon - and optionally show status text on an Xteink X4's e-paper display - using [ESPClaw](https://github.com/Seeed-Projects/espclaw), a $5-chip AI agent firmware (ReAct tool-calling loop, runs directly on ESP32-C3/S3, no server needed) as the brain.

```
LLM (Claude/GPT/etc, via ESPClaw's agent loop)
    │  tool calls: switch_press_button / switch_move_dpad / switch_move_stick / x4_show_text
    ▼
ESP32-C3 or -S3 running ESPClaw + this patch
    │  ESP-NOW (wireless, no wire between boards)              │  e-paper SPI (X4 only)
    ▼                                                            ▼
ESP32-WROOM-32D running ../ESP32 (lightly modified)           Xteink X4 display
    │  Bluetooth Classic HID
    ▼
Nintendo Switch
```

This is a different front end than [`../ESP32-C3-Bridge`](../ESP32-C3-Bridge/) (which serves a human-operated web page). Both talk to the WROOM-32D over the same wireless ESP-NOW protocol and can coexist on separate boards - use whichever front end fits what's actually deciding the button presses: a person (`ESP32-C3-Bridge`) or an LLM (this one).

## Why ESPClaw specifically

ESPClaw already ships everything an on-device agent needs - WiFi, an LLM tool-calling loop (Anthropic/OpenAI/OpenRouter/Ollama/custom), and a clean `tool_*.c` registration pattern (see `main/tool/tool_gpio.c` in their repo) - and, unlike the original [mimiclaw](https://github.com/memovai/mimiclaw) project it's derived from, it **officially supports ESP32-C3** (`sdkconfig.defaults.xiao_esp32c3` / `sdkconfig.defaults.esp32c3` in their repo), not just ESP32-S3. That means the same C3 board (e.g. a Seeed XIAO ESP32C3, or a Xteink X4) can run the whole agent, the wireless link to the WROOM-32D, *and* drive the X4's own display - no third board, and no wires, required.

This patch adds six new tools to ESPClaw's registry:

| Tool | What it does |
|---|---|
| `switch_press_button` | Tap a named button (`A`,`B`,`X`,`Y`,`L`,`R`,`ZL`,`ZR`,`MINUS`,`PLUS`,`LCLICK`,`RCLICK`,`HOME`,`CAPTURE`,`SL`,`SR`) - press, hold `hold_ms`, release. |
| `switch_move_dpad` | Push a D-pad direction, hold, release back to center. |
| `switch_move_stick` | Push the left stick toward `(x, y)` (-100..100 each), hold, re-center. |
| `switch_link_status` | Report whether the ESP-NOW link to the WROOM-32D is configured (a valid peer MAC is set). |
| `x4_show_text` | Show up to 6 lines of status text in a banner on the Xteink X4's e-paper display (`\n`-separated). ~0.6s partial refresh. |
| `x4_clear_display` | Full-screen white clear with a full refresh (~1.6s) - use before a completely different screen to avoid ghosting. |

The switch tools call into a new `hal_espnow_switch` module that sends a small [ESP-NOW](https://www.espressif.com/en/solutions/low-power-solutions/esp-now) packet (`[buttons:u16, dpad:u8, lx:u8, ly:u8]`, same bit meanings as `../AVR/source/firmware/utils/client.py`'s `BTN_*`/`A_DPAD_*` constants) directly to the WROOM-32D's radio - no router, no wire. This requires the small wireless-input addition to `../ESP32` described in its own README (`espnow_recv_cb()`/`apply_synced_packet()` in `main.c`) - that firmware is no longer fully "unmodified" the way it was in the wired design, but the change is additive: the wired UART path still works exactly as before, and either input source can drive the controller. The display tools call `hal_epd_x4`, a from-scratch ESP-IDF port of the SSD1677 command sequence from [ZinggJM/GxEPD2](https://github.com/ZinggJM/GxEPD2)'s `GxEPD2_426_GDEQ0426T82` class (same panel; GxEPD2 is Arduino-only, so this re-expresses the same commands over native ESP-IDF SPI) plus a built-in 5x7 bitmap font (verbatim from [Adafruit-GFX-Library](https://github.com/adafruit/Adafruit-GFX-Library), BSD-licensed, see `files/main/hal/font5x7.h` for the notice) - no Arduino/GxEPD2/Adafruit_GFX dependency pulled in.

**The display tools are specific to the Xteink X4's hardware** (SPI pins are hardwired in `hal_epd_x4.c`, not user-configurable) - they're a no-op-safe failure on any other board (`hal_epd_x4_init()` just logs a warning if the SPI/GPIO setup doesn't take). The switch tools work on any board with WiFi (which is to say, any ESPClaw-supported board).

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
- **`main/main.c`** - `#include "hal/hal_espnow_switch.h"` + `#include "hal/hal_epd_x4.h"`, and call `hal_espnow_switch_init()` and `hal_epd_x4_init()` right after `hal_gpio_init()`. Order matters: ESPClaw's own `wifi_mgr_init_and_connect()` must have already run (it does, at step 3 in the stock `main.c`, before GPIO/HAL init at step 5) since ESP-NOW needs WiFi station mode already up.

If you only want the switch tools (no display), skip `hal_epd_x4.*`, `font5x7.h`, `tool_x4_display.c`, and their `builtin_tools.def`/`tool_registry.c`/`main.c` lines.

## Pairing (no wiring required)

1. **Flash the WROOM-32D first** (`../ESP32`, with the wireless-input addition - see its README). Set WiFi SSID/password via `idf.py menuconfig`. After it boots and joins WiFi, its serial monitor logs a line like:
   ```
   I (1234) espnow_link_init: ESP-NOW ready. This board's MAC: aa:bb:cc:dd:ee:ff (enter this as the peer MAC on the C3 side)
   ```
   Note that MAC address.
2. **Set it on the ESPClaw side**: `idf.py menuconfig` under "ESPClaw Configuration" → "Switch Controller Link" → `ESPCLAW_SWITCH_ESPNOW_PEER_MAC` → paste the WROOM-32D's MAC. Make sure `ESPCLAW_WIFI_SSID`/`_PASSWORD` (top-level "ESPClaw Configuration" options) are set to the **same network** the WROOM-32D joined - ESP-NOW peers must share a radio channel, and joining the same AP is what pins both boards to it.
3. Flash ESPClaw. Its own boot log likewise prints its MAC - optionally set that as `ESPNOW_PEER_MAC` on the WROOM-32D side too (via its own menuconfig) if you want it to reject packets from any other sender; leave it blank there to accept from anyone.

If you're setting this up on an Xteink X4, good news: since there's no wire to run for the switch link, none of the board's GPIOs are needed for it - only the display tools (`x4_show_text`/`x4_clear_display`) touch hardware pins on the C3 itself, and those are the display's own already-fixed pins.

## Building

```sh
idf.py set-target esp32c3   # or esp32s3
idf.py menuconfig           # set LLM backend/API key and WiFi under "ESPClaw Configuration",
                             # and the WROOM-32D's MAC under "Switch Controller Link"
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Then talk to it through whatever channel you enabled (Telegram, serial CLI, etc. - see ESPClaw's own README) and ask it to play. It'll call `switch_press_button`/`switch_move_dpad`/`switch_move_stick`/`x4_show_text` on its own as part of its normal tool-use loop, the same way it'd call `gpio_write` or `web_search`.

## Safety notes

- `hold_ms` is clamped to `ESPCLAW_SWITCH_MAX_HOLD_MS` (default 5000ms) so a single tool call can't block the agent loop indefinitely.
- The right stick isn't exposed - it's always sent centered, which the WROOM-32D firmware's Joy-Con-L simplification logic already treats as "no input" and falls back to D-pad/left-stick, matching `../ESP32-C3-Bridge`'s behavior.
- ESP-NOW here runs unencrypted (`encrypt = false`) for simplicity. Anything in radio range on the same channel could technically spoof packets claiming to be the paired peer - `ESPNOW_PEER_MAC` filtering on the WROOM-32D side is a basic sanity check, not real security. If that matters for your setup, ESP-NOW supports per-peer encryption (PMK/LMK) - not wired up here, but a reasonable hardening to add.
- If the wireless link drops mid-press (the C3 loses power, walks out of range, etc.), the WROOM-32D neutralizes automatically after `UARTSWITCHCON_ESPNOW_TIMEOUT_MS` (default 1000ms, configured on the WROOM-32D side) rather than leaving a button stuck held.
- `x4_show_text` allocates a transient buffer sized to its banner region (800x200px / 8 = 20000 bytes) per call, freed immediately after. On a PSRAM-less C3 that's a real chunk of the ~400KB SRAM budget - if you see allocation failures, shrink `X4_BANNER_H` in `tool_x4_display.c` or call it less frequently alongside other memory-heavy tools.
- The display driver is a faithful port of GxEPD2's proven command sequence and pin mapping, not a reverse-engineered-from-scratch one, but it's still untested on real hardware by me - e-paper bring-up is fiddly (timing, refresh artifacts). Validate `x4_clear_display` and a short `x4_show_text` call first before relying on it.
- Give the agent's persona/system prompt explicit context about what game/situation it's controlling - without that, tool calls alone don't tell the LLM *what* it's looking at or *why* to press anything or what to show. This patch only wires up the actuator/display side; the "AI plays a game" loop (feeding it screen state, deciding strategy) is on you to build via ESPClaw's other tools/channels or a companion app.
