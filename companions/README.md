# MRStar Sync v0.4 setup

This runs on the ESP32 only, not the MR Star LED controller. The stock BLE
protocol currently supports whole-bar hue/saturation and a brightness byte.
Individual LED control is still unconfirmed. No update command is used.

1. Flash the ESP32 application at 0x20000 if installed in the initial OTA slot.
2. Connect phone to MRStar-Lab (existing setup credentials), open 192.168.4.1.
3. Join your trusted 2.4 GHz home Wi-Fi, record LAN IP and API token, enable sync.
4. Test ambient color and GTA effect in the dashboard. Management remains on AP.
   The token-protected LAN HTTP API is unencrypted; do not expose it to the internet.
   Credentials/token are stored in ESP32 NVS, not returned over LAN.

## Windows desktop, games and video (capture-permitted content)

Install Python 3 and run PowerShell from this folder:

    py -m pip install -r requirements.txt
    $env:MRSYNC_TOKEN = "YOUR_TOKEN"
    py screen_sync.py --url http://ESP32_IP --monitor 1

Select the TV's monitor index. A capture-permitted fullscreen/borderless game
or video can supply colors. Protected surfaces may appear black.
Only averaged RGB values leave the PC. Ctrl+C stops the sender.

For an external HDMI source, use a supported USB video capture device on the PC
and only non-protected content:

    py -m pip install opencv-python
    py screen_sync.py --url http://ESP32_IP --camera 0

No hardware modification of the bar is needed; HDMI capture hardware may be
needed for external sources. The ESP32 itself cannot decode HDMI.

## GTA V (PC Story Mode only)

Install a compatible ScriptHookV and ScriptHookVDotNet v3 for your game build.
Copy MRStarWanted.cs into the GTA V scripts directory. Create MRStarWanted.ini
in that folder with two lines: base URL (e.g. http://10.0.0.42), then the token.
The script sends desired wanted level every 500 ms, reads game state only,
and runs network requests off the game thread. Do not use mod loaders in GTA
Online. If the script/game stops, police mode expires after 2.5 seconds.
The desktop sender can run concurrently; game wanted lights override it.
Actual ScriptHook version compatibility and hardware output remain untested.

## Android TV / Google TV and other sources

Install a compatible consent-based Android screen grabber (e.g.
https://github.com/evanwhitt/hyperion-android-reborn) and a Hyperion NG 2.1+
server on your LAN, following its setup documentation. Configure an LED layout
on a working instance; the bridge uses Hyperion's getLedSnapshot JSON API.
Protected playback, other HDMI inputs, or devices that produce black frames
are not bypassed. A compatible USB HDMI grabber can also supply Hyperion.

    $env:MRSYNC_TOKEN = "YOUR_TOKEN"
    $env:HYPERION_TOKEN = "YOUR_HYPERION_TOKEN"
    py hyperion_sync.py --hyperion http://HYPERION_IP:8090 --url http://ESP32_IP --instance 0

This uses the existing grabber and Hyperion service, not a new Android APK.
Do not run multiple ambient senders simultaneously; last ambient packet wins.
The ESP32 API supports "rgb R G B" (0..255) and "wanted N" (0..5) posted to
/sync with X-MRSync token. It caps brightness command to 25 (firmware-specific
scale), rate limits writes and coalesces color events; stale input sets brightness
0, actual bar response depends on stock firmware. Sync off stops transmitting.

## Native DualShock 4 effects (any compatible Windows game)

This is independent of GTA V scripts: the game writes output to a virtual
DualShock 4 and the PC forwards the reported RGB to MRStar. A physical
SDL-mapped controller supplies input. This can include an Xbox controller,
DualSense, DualShock 4 or Steam Controller when SDL recognizes it. Not every
game accepts virtual controllers or emits DS4 lightbar effects on PC.
Do not bypass games' device restrictions. Stop the old GTA script and desktop
sender when using the new relay. The adapter forwards standard buttons, sticks,
triggers and D-pad, not motion/touch coordinates, audio or physical rumble.

Install the official retired ViGEmBus 1.22.0 from
https://github.com/nefarius/ViGEmBus/releases/tag/v1.22.0
if not already installed (kernel driver, no ongoing maintenance). Do not
install an older driver bundled with Python. Use Python 3.11 or 3.12:

    $env:VGAMEPAD_SKIP_VIGEMBUS_INSTALL = "true"
    py -m pip install -r requirements-ds4.txt
    $env:MRSYNC_TOKEN = "YOUR_TOKEN"
    py ds4_lightbar.py --list
    py ds4_lightbar.py --url http://ESP32_IP --controller 0 --log ds4-output.jsonl

Start the game after the virtual controller is created. Disable Steam Input
for that game if it substitutes XInput instead of exposing the virtual DS4.
If the game sees both pads and double inputs occur, configure normal device
selection or the official HidHide utility (allow the exact Python executable
to see the physical pad; never hide the virtual pad). Do not attempt to
bypass anti-cheat restrictions. The game might require a genuine physical DS4.

Basic capture is a ViGEm RGB callback. Auto mode tries a newer full report API
if exported by the installed client DLL; older bundled clients only expose
RGB. Use --capture rgb if raw capture does not work. Raw USB report 05
flags and blink timers are parsed and optional JSONL logs store report bytes,
RGB and notification motor values. Short hardware blink timing is slowed by
design (at least 360 ms per phase), and game-driven rapid color changes are
coalesced by the ESP32. No guarantee of exact timing or genuine DS4 USB
identity. Use --lightbar-only to create a virtual pad with no input mapping.
The Windows driver and actual game output have not been hardware tested.

Sources:
- https://github.com/yannbouteiller/vgamepad
- https://github.com/nefarius/ViGEmClient/blob/master/include/ViGEm/Client.h
- https://github.com/torvalds/linux/blob/master/drivers/hid/hid-playstation.c

## Camera TV lighting dashboard (all visible TV sources)

Join the ESP32 to the home Wi-Fi in its existing setup page and enable sync.
The ESP32 stays on the home LAN; no changes to firmware or the light bar are
needed. Start this browser dashboard relay on the Windows PC:

    $env:MRSYNC_TOKEN = "YOUR_TOKEN"
    py camera_sync.py --url http://ESP32_IP

Open http://localhost:8765 on that PC, enter the token and start its webcam.
Aim it at the TV, drag a crop rectangle to exclude the room, and adjust
intensity, color boost and smoothing. It emphasizes colorful perimeter
samples rather than precise colors. No images leave the browser. Keep the
camera browser visible; mobile browsers may suspend backgrounded pages.

For a phone on the same home network, use a trusted HTTPS endpoint. Example
with a locally trusted certificate (mkcert is one option; install and trust
only your own local CA on the viewing device, never distribute its private
key). Generate a certificate for the PC's actual LAN IP; use that address
below and allow the selected port only on your private Windows network:

    py camera_sync.py --url http://ESP32_IP --listen PC_LAN_IP --cert cert.pem --key key.pem

Open https://PC_LAN_IP:8765 on the phone. A mere HTTP LAN URL or an untrusted
certificate does not reliably grant browser camera permissions. Alternatively,
serve the localhost dashboard through an existing trusted private HTTPS
reverse proxy (such as Tailscale Serve, not Funnel). No internet exposure
or cloud video processing is necessary. The phone must trust the certificate.
Camera hardware and browser permission behavior have not been tested here.

To combine camera and native controller effects, send the DS4 companion to
the relay instead of directly to the ESP32:

    py ds4_lightbar.py --url http://localhost:8765 --controller 0 --log ds4-output.jsonl

For a direct TLS relay replace localhost URL with its trusted HTTPS address.
Both processes use the same MRSYNC_TOKEN. The camera dashboard chooses
controller priority or camera-only mode. After DS4 reports begin, its
keepalives retain controller priority until you stop that companion, or switch
to camera-only. If the game stops emitting reports but the companion is still
running, it retains the last color; stop the companion to return to the camera.
The relay expires each input after 3 seconds and sends only one source to the
ESP32. Unplugging the camera or closing its page expires the camera source.
The current bar displays one sampled color, not independently controlled zones.
