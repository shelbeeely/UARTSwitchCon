The ESP32 interface is based off of [Nathan Reeves' BlueCubeMod](https://github.com/NathanReeves/BlueCubeMod) (and a fork of it, [OpenSwitchPad](https://github.com/agustincampeny/OpenSwitchPad)).

Recommended UART Pins:

- Breakout board's USB-UART bridge
    - UART0
    - TX - TX
    - RX - RX
- UART2 if the bridge acts up. Needs an extra USB-UART bridge.
    - UART2
    - TX - 19
    - RX - 26
    
Additional packets for the BT conversation was gotten from the logs of: [JoyControl](file:///home/tony/git/UARTSwitchCon/ESP32/source/firmware/build/old) for Linux machines.

More fundamental bits of information for BT conversation was gotten from the amazing work from [dekuNukem and team at Nintendo\_Switch\_Reverse\_Engineering](https://github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering/).


---

Compilation ~~Instructions~~ Tips (Linux):

Download this fork of a fork. 

[https://github.com/NathanReeves/esp-idf](https://github.com/NathanReeves/esp-idf) 

In case anything happens to it, I forked it myself.

[https://github.com/nullstalgia/esp-idf](https://github.com/nullstalgia/esp-idf) 

You're gonna need some binaries,

[https://docs.espressif.com/projects/esp-idf/en/release-v3.0/get-started/linux-setup.html](https://docs.espressif.com/projects/esp-idf/en/release-v3.0/get-started/linux-setup.html) 

Look at `add_path.sh` in my fork if you get tired of the original not working.

## ESP32-WROOM-32D quick start

The WROOM-32D uses the original ESP32 Bluetooth Classic firmware. On a
development board with a USB-to-UART bridge, connect that USB port to your
computer. The Switch connects wirelessly. A bare module requires an external
3.3 V UART adapter and a suitable power supply.

The **ESP32 firmware** Actions workflow builds the default controller profile
with the patched ESP-IDF revision and its matching Xtensa toolchain. With that
same build environment, run `make flash ESPPORT=/dev/ttyUSB0` from
`ESP32/source/firmware` to use the offsets from the checked-in configuration.

Open **Controllers → Change Grip/Order** on the Switch and reset the ESP32.
After pairing, reset the ESP32 before starting a fresh serial smoke test.
From the repository root run:

```sh
python -m pip install pyserial
python tools/switchcon_smoke.py /dev/ttyUSB0
python tools/switchcon_smoke.py /dev/ttyUSB0 --tap-a
```

Use your board's serial port, such as `COM5` on Windows. Reset the board between
commands because the firmware expects a fresh handshake. The optional tap
uses the legacy sideways-controller mapping. Check the mapped press and
release in the Switch's controller button test. A report acknowledgement
indicates firmware activity and may arrive independently of a specific packet.

The workflow uses the legacy patched SDK as a build baseline. Record your
console model and system version when reporting pairing or reconnect results.

## PiShock 2023

The [PiShock 2023 board](https://wiki.openshock.org/hardware/boards/pishock/2023-pishock)
uses GPIO12 for its onboard 433 MHz transmitter. The default build disables
status LED output and leaves this pin unconfigured by UARTSwitchCon. Keep
receivers powered off while testing the repurposed board. Flashing replaces
the installed application firmware.

The PiShock 2023 build uses GPIO2 for its onboard status LED. It blinks
while waiting for a Switch connection and stays lit when connected. Use the
`pishock-2023` Actions artifact, or build and flash from
`ESP32/source/firmware` with `make BOARD=pishock-2023 flash ESPPORT=/dev/ttyUSB0`.
Use a clean build when switching board profiles. The onboard USB serial
connection handles both flashing and controller input.

[OpenShock PiShock 2023 board definition](https://github.com/OpenShock/Firmware/blob/862566ed6e2e216173ef8124bd39ebe72d86bfb1/boards/Pishock-2023.defaults)

For another board with a dedicated status LED, set `UARTSWITCHCON_LED_GPIO` as a
compiler definition to the GPIO wired to that LED.

On the photographed PiShock PCB, **SW2 (IO0)** is the boot button and
**SW1 (EN)** is reset. If automatic flashing fails, hold SW2, press and release
SW1, then release SW2. Start the flash again. After flashing, press SW1
with SW2 released to boot normally. The USB-C port uses a CH340G USB-to-UART
bridge.

Two LED packages are visible at D1 and D6. OpenShock's board definition
confirms one firmware-controlled LED on GPIO2. The mapping between the
physical packages and their electrical connections needs confirmation
before adding another LED output.

## Phone-only PiShock setup

Set the repository's Pages source to GitHub Actions. A successful build on
`master` publishes the installer with binaries and offsets from that build.
The installer uses Chrome's WebUSB connection to the CH340G on Android.

After flashing, reset with SW1. Open Controllers → Change Grip/Order on the
Switch. On your phone, join the WPA2 network `UARTSwitchCon` with password
`SwitchCon2023`, choose to stay connected if prompted, and open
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

1. Join the UARTSwitchCon hotspot and open `http://192.168.4.1/`.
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
`ota_data_initial.bin` at `0x18000`, and `OpenSwitchPad.bin` at `0x20000`.
The previous UARTSwitchCon settings partition keeps its address and size.
Use all four files from the same build. The Pages installer selects them
automatically.

Join home Wi-Fi and open **Firmware updates** on the device page. Tap
**Check for updates** and **Install update**. Your browser downloads the
PiShock application from GitHub Pages and uploads it to the board. With no
internet connection, choose an already downloaded OTA-capable
`OpenSwitchPad.bin` in the same section. Keep the unit powered until it
reboots.

The updater validates the app and writes the inactive slot before selecting
it. The bootloader can return to the previous app if a pending update resets
before the web server initializes. Use firmware from this project on a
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

Choose **Auto**, **Vertical**, or **Horizontal** in the Controller tab.
Auto follows the phone's orientation. Choose a game in **Cheats** to see
its individual codes and groups, or choose **Imported sequences** for
custom codes.

Play a code during live gameplay. The page sends the full sequence to
the PiShock in one request. The device schedules the presses and
releases locally and stops if the Switch disconnects. A new manual input
or **Stop sequence** cancels playback. The completion message means the
controller sent the sequence. Watch the game for activation.
