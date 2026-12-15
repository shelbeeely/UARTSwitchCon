# PadPatch setup on PiShock 2023

PadPatch targets the PiShock 2023 ESP32-WROOM-32D. The controller bridge
requires both Bluetooth Classic and BLE.

The PiShock's USB-C port uses a CH340G bridge for flashing and serial input.
GPIO2 drives the status LED, which blinks while waiting for a Switch connection
and stays lit when connected. GPIO12 is wired to the onboard 433 MHz transmitter.

[PiShock 2023 board reference](https://wiki.openshock.org/hardware/boards/pishock/2023-pishock)

## Install and recover

Use the [web installer](https://shelbeeely.github.io/UARTSwitchCon/) or the
`pishock-2023` firmware artifact from GitHub Actions. USB installation replaces
the installed application. If automatic bootloader entry fails, hold **SW2
(IO0)**, press and release **SW1 (EN)**, then release SW2. Retry with the
installer's manual boot option. After flashing, tap SW1 with SW2 released.

For this branch, install ESP-IDF **5.5.2** and run `idf.py build` in
`ESP32/source/firmware`. The OTA partition table keeps the same offsets as
the legacy PiShock build.

### Test the migration and roll back

An already OTA-capable PiShock can move to PadPatch through the existing web
updater. It can also upload the app-only `PadPatch.bin` from the published
installer or `OpenSwitchPad.bin` from the firmware artifact. Keep a recovery
copy of the previous build. Bluetooth pairing and boot behavior require
hardware verification.

In **Device → Updates → Firmware updates**, upload the recovery build's
`PadPatch.bin` or choose **Restore previous firmware** if the desired
image is already in the other slot. Current builds keep the selected
firmware without a confirmation deadline. Each OTA upload replaces the
inactive slot. Keep your recovery binary outside the PiShock. If the web UI
is unreachable after reset, use USB recovery with the matching installer
files. See the [recovery build and hardware checklist](MAINTAINING.md).

## Connect from your phone

After flashing, reset with SW1. Open Controllers → Change Grip/Order on the
Switch. On your phone, join the WPA2 network `PadPatch` with password
`PadPatch2023`, choose to stay connected if prompted, and open
`http://192.168.4.1/`. The network accepts one station and the page runs
entirely on the board. Use it in a trusted area since the default password is
public. The firmware releases held inputs after about 350 ms without updates.

### Import game button cheats

In the phone controller, open **Cheats** and choose **Import custom sequences**, then paste a list
or upload a plain-text file. Use one sequence per line. Prefix a sequence
with a descriptive name and a colon to identify it later.

```text
Game / Example: UP UP DOWN DOWN LEFT RIGHT LEFT RIGHT B A
Game / Timed example: L+R@250 WAIT@500 A
```

Use the on-screen controller button names or UP, DOWN, LEFT, RIGHT, PLUS,
and MINUS. Separate simultaneous buttons with a plus sign. Add `@75` through
`@5000` to override the default 100 ms duration. WAIT inserts a neutral delay.
The player adds a short release between presses, including repeats of the
same button. Select a saved sequence and tap **Play sequence** when the game
is ready to receive it. **Stop sequence**, **Release all**, manual input, or
leaving the tab cancels playback. Imports are stored in this browser for the
local controller page. The importer accepts controller inputs only. Cheat
formats that modify game memory cannot be replayed by the controller.

### Built-in GTA Vice City cheats

The PiShock cheat build pairs as a **Pro Controller** so D-pad and all four
shoulder buttons retain their individual inputs. After installing the build,
open **Controllers → Change Grip/Order**, pair the Pro Controller, and use
**L + R** if the console prompts for it. In the controller page, open
**Cheats**, choose a cheat under **Built in · GTA Vice City**,
and tap **Play sequence** during gameplay. No import or internet connection
is needed. The built-in list and your browser's imported sequences coexist.

The included list preserves the supplied Switch sequences. Missing separators
in Full Health, Full Body Armor, and Quick Clock are interpreted as individual
presses. The supplied Hotring Racer 1 and 2 entries use identical inputs.

San Andreas also includes 67 presets from the supplied Switch list. Entries
marked confirmed nonworking were omitted. Spawn Hunter treats the missing
separator between R and ZR as two presses.

Both games have curated groups alongside the individual cheats. Select a group
to preview its order, then play it during gameplay. An 800 ms neutral pause
separates each code. The group sends controller inputs and cannot confirm
whether the game accepted each code.

### Join home Wi-Fi and pair from the controller page

1. Join the PadPatch hotspot and open `http://192.168.4.1/`.
2. Open **Wi-Fi and Switch pairing**, enter your 2.4 GHz network credentials,
   and tap **Save and join**. The device saves the network and reconnects on boot.
3. When a home-network address appears, join that network from your phone and
   open the displayed `.local` hostname or numeric IP. The numeric address
   also works on networks or clients without mDNS.
4. On the Switch, open **Controllers → Change Grip/Order**. On the controller
   page, tap **Pair Switch**, then use **L + R** if prompted. Pair Switch
   disconnects an existing controller session to let the device advertise again.

The hotspot stays enabled for recovery, including after invalid credentials.
Use **Forget Wi-Fi** from the hotspot to remove saved credentials. The device
accepts input and settings from browsers on its local network, so use a network
whose clients you trust.


With the PiShock already running, hold SW2 (IO0) for two seconds to request
the same Switch pairing action as the web button. Open **Change Grip/Order**
on the Switch first. Holding SW2 while resetting with SW1 still enters the
ESP32 download bootloader. A release after startup is required before a long
press can trigger pairing.

### Wi-Fi firmware updates

Install the OTA-capable build once over USB. The migration writes the
bootloader at `0x1000`, `partitions_pishock_ota.bin` at `0x10000`,
`ota_data_initial.bin` at `0x18000`, and the app image at `0x20000`.
The existing settings partition keeps its address and size.
Use all four files from the same build. The Pages installer selects them
automatically.

Join home Wi-Fi and open **Firmware updates** on the device page. Tap
**Check for updates** and **Install update**. Your browser downloads the
PiShock application from GitHub Pages and uploads it to the board. With no
internet connection, choose an already downloaded OTA-capable
`PadPatch.bin` in the same section. Keep the unit powered until it
reboots.

The updater validates the app and writes the inactive slot before selecting
it. Current builds disable automatic rollback. The web UI can manually restore
a compatible previous image. Use firmware from this project on a
trusted local network. This build checks the ESP image and project metadata.

### Update cheat lists independently

Open **Game cheats and macros → Update lists from GitHub**. The browser
downloads and validates `cheats/catalog.json` and saves the catalog for that
browser and device address. The last saved catalog remains available
offline. The original presets remain available if there is no saved catalog.
Imported sequences are stored separately.

To publish corrections, edit `cheats/catalog.json` on `master` and increment
`revision`. Each game has an array of `Name: BUTTON BUTTON` entries.
Groups are `[game, name, [cheat names in playback order]]` and must reference
individual entries in the same game. Catalog-only changes do not run the
firmware workflow.

Try **Fast** during live gameplay if an otherwise correct code does not
activate. Explicit `@milliseconds` timings, waits, and inter-code pauses are
preserved. Use the Switch's controller button test to check D-pad directions
and individual shoulder buttons if an entire game list fails.


### Touch and physical gamepad controls

The **Controller** tab has two draggable analog sticks, separate L3/R3 push
buttons, the D-pad, ABXY, shoulders, plus/minus, Home, and Capture. **Cheats**
holds the GTA catalog and importer. **Setup** holds pairing, network settings,
and firmware updates.

Pair a physical controller with the phone, then open **Physical gamepad →
Enable gamepad** in the Controller tab. The page forwards standard-mapped
controllers exposed by the browser's Gamepad API. The UI reports when the
browser does not expose a standard mapping. The ESP32 also accepts the
original three-byte web input packets from existing clients.


### Controller layout and cheat playback

Tap **Full screen** above the tabs to hide the browser chrome. **Exit full
screen** restores it. The button appears in browsers that expose the
Fullscreen API.

Choose **Auto**, **Vertical**, or **Horizontal** in the Controller tab.
Auto follows the phone's orientation. Choose a game in **Cheats** to see
its individual codes and groups, or choose **Imported sequences** for
custom codes.

Play a code during live gameplay. The page sends the full sequence to
the PiShock in one request. The device schedules the presses and
releases locally and stops if the Switch disconnects. A new manual input
or **Stop sequence** cancels playback. The completion message means the
controller sent the sequence. Watch the game for activation.

The Controller tab's **Input test** shows the most recent input the PiShock
accepted from that browser. Use the Switch's controller test to verify what
the console actually receives. The connection indicator is visible in every
tab and offers pairing when the Switch is disconnected. Select a cheat or
group and tap **Pin** to keep it at the top of its game list.

If OTA fails, keep the running firmware and read the stage and ESP-IDF error
shown by the updater. Older builds give a generic failure message. A USB
recovery installation uses the four OTA migration files listed above.

### Original Steam Controller

This experimental feature uses the 2015 Steam Controller with Valve's BLE
firmware. Turn it off, then hold **Y** and press **Steam** to enter BLE pairing.
Open **Steam Controller → Pair Steam Controller**. After
pairing the Switch separately, the PiShock bridges controls directly.

The stick maps to the left stick. The right trackpad maps to the right stick
and its click to R3. Face buttons keep their physical labels. **Test left
haptic** and **Test right haptic** send distinct pulses. **Relay Switch rumble**
translates active Switch rumble packets into short Valve trackpad pulses.
This approximation preserves which side is active.

Protocol references: [SDL's 2015 BLE input decoder](https://github.com/libsdl-org/SDL/blob/main/src/joystick/hidapi/SDL_hidapi_steam.c),
[Valve BLE GATT notes](https://gist.github.com/tiehichi/aa714f976fab5f608996dc2a27ba94b3),
and [Linux Steam haptic command format](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-steam.c).

After the first successful pairing, the PiShock remembers the controller and
reconnects when it advertises again in Valve BLE mode, including after a PiShock
reboot. The pairing button can still select another controller.

Use **Steam Controller → Button mapping** to remap digital inputs, including both rear paddles. Saved bindings apply on the PiShock after reboot.
Use **Macro triggers** to store up to four sequences on the PiShock. Assign a
paddle or a physical button combination. A trigger runs once per press and
uses the same sequence timing as the Cheats tab.

#### Steam Controller connection chime

After the Valve BLE link is ready, the PiShock defaults to playing
**Dragonborn – Optimized Connection Chime** through both trackpads. The right
pad plays Lead Horn and the left pad plays Low Strings. In **Steam Controller → Haptics and connection chime**, preview the current tune,
import a replacement MusicXML file, turn playback on connection off, or restore
the default. The PiShock retains imported notes and the playback setting across
reboots. The stock power-on and shutdown sounds remain under Valve firmware control.

Use an uncompressed partwise MusicXML file with one melody per part. A single
part plays on the left. For two parts at a shared tempo, name them Left and
Right to select the pads, or order the lead (right) first and accompaniment
(left) second. Ties and rests are supported. Each part accepts pitches C1–B7 (~33–3951 Hz),
50–4000 ms per note or rest, and up to 96 notes or rests within 15 seconds.
Pitch audibility varies across the range because the trackpads generate the sound.
With the controller connected, select **Play pitch sweep (C1–B7)** under
**Connection chime** to play all 84 pitches in ascending order on the left pad,
pause for half a second, then repeat on the right pad. Playback takes about 27 seconds.

### Game profiles

Use the Game selector to activate General, Vice City, or San Andreas. San
Andreas can store separate Modern and Classic button maps and macro triggers.
Match the scheme in the game's Controls menu. In Steam Controller → Button
mapping, select On Foot, In Vehicle, BMX, or Flight to see the corresponding
Switch action labels. The context changes the labels. The map belongs to the
active game and scheme.

The Cheats tab shows built-in and imported sequences for the selected game.
Existing unassigned imports remain in General / Imported.

In **Steam Controller**, use **Find a button** or **Detect combination** to
identify held physical inputs. Preview a macro to see each Switch button
state and its duration. **Steam + Back** cancels a running sequence.

The board status LED blinks slowly while scanning and quickly during the
handshake. It stays steady while Steam or Switch is connected outside a scan.
The pairing panel retains the last failure until the Steam link succeeds.

Save right-trackpad sensitivity, dead zone and inversion per game profile.
Enable a profile-cycle chord and select at least two profiles to cycle
without the browser. Short left/right haptics indicate General/Vice City.
Long left/right haptics indicate San Andreas Classic/Modern. The tab can
export, restore, or copy an active profile's button mapping, trackpad tuning
and four macro slots.

Use **Forget Steam Controller** to remove the remembered BLE peer and its
local bond, or **Reconnect now** to scan for it on demand. Pausing automatic
reconnect skips future background scans until resumed or rebooted. The input
monitor shows the physical button, its mapped Switch output, and the latest
report accepted for submission by the Switch HID stack.

The left pad supports click or touch D-pad and left-stick emulation. The
right pad supports an absolute right stick, relative trackball movement,
a touch D-pad, or horizontal-only camera aiming. Either pad can be turned off.
In **Macro triggers**, choose either paddle and bind **Toggle right trackball**,
**Cycle left pad mode**, or **Cycle right pad mode**. A tap or a 350 ms hold changes the active
mode until it is changed again or the profile is reloaded. Trackball mode derives
stick deflection from swipe speed. Faster flicks coast longer, up to 650 ms.
For a momentary override, bind **Trackball while held**. Hold the paddle while
you swipe and lift your thumb, then release the paddle to stop the coast
and return to the prior pad mode. **Edge spin** uses right-pad swipes for aiming and keeps turning near the rim.
**Precision aim** softens right-pad movement near the center. **Steering**
maps the left pad to the left stick’s horizontal axis. **Radial macro menu**
plays the current profile’s sequence slots 1–4 by clicking up, right, down,
or left. Leave the macro trigger blank for a radial-only sequence. Enable
touch and click feedback for tactile ticks when moving between sectors.

Use **Swap left pad and stick** under **Trackpads** or bind the same action
under **Macro triggers**. The pad becomes the analog stick, including L3
with the default mapping. The physical stick takes over the directional
or radial pad role. If the pad mode already uses the left stick output,
the physical stick instead acts as a touch D-pad while swapped. Macro triggers still refer to physical controls. The
swap is active until toggled again or the PiShock restarts.

Touch and click feedback has a per-profile
strength setting. Switch HD Rumble is translated independently per side
using the dominant encoded band for each actuator. The strength control
limits pulse duration on the Steam Controller.

Use **Steam Controller → Scan nearby BLE devices** to see advertised
names, addresses, and signal strength. Select your controller to use its
address for the pairing scan.

The local controller interface follows the selected game's theme across
all tabs. San Andreas additionally shows a controller action reference
for the selected Classic or Modern scheme and game context.

Entering an address and pressing **Pair by address** saves it as the
automatic reconnect target, even when the first connection has yet to succeed.
A recent result from **Scan nearby BLE devices** can be used directly, including
its advertised address type. **Find and pair Steam Controller** scans by name, even when the address field
contains an older value. Automatic reconnect looks for the saved controller
address, including directed BLE advertisements from the controller's normal
reconnect mode. Use **Find and pair Steam Controller** to select a new pairing.

### Output hosts and controller feedback

The Device tab can save the active Bluetooth Classic host in either of two
slots. Choose a slot in the web UI or press Back + Start on the Steam Controller
to cycle slots. Open Bluetooth settings on the selected host to connect. The
PiShock accepts that host and rejects other hosts while the slot is selected.
The saved addresses survive a reboot. The restriction starts at Any paired
host each boot. Pair host and SW2 also return to Any paired host.

The Steam tab has separate Connect, Controls, Feedback, and Hardware sections.
Test input mutes output for up to one minute. The Feedback section controls
trackball friction through a maximum coast time and short haptic cues.
To zero the gyro, place the controller still while raw motion is streaming.
Gyro zero resets on disconnect. The Device tab can export all four profiles
and restore them from a single JSON file. This changes active profiles briefly
and is best done between play sessions.
