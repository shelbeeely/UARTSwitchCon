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
