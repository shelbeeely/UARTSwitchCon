"""Windows controller -> virtual DS4 -> actual lightbar output -> MRStar Sync."""
import argparse
import ctypes
import json
import os
import sys
import threading
import time
import urllib.request
from dataclasses import dataclass, replace

BLACK = (0, 0, 0)
SUCCESS, TIMEOUT = 0x20000000, 0xE0000018

@dataclass(frozen=True)
class Light:
    rgb: tuple = BLACK
    on: int = 0
    off: int = 0
    epoch: float = 0.0

    def visible(self, now):
        if self.on and self.off:
            # The BLE bar cannot reproduce short hardware blink pulses.
            on, off = max(.36, self.on / 100), max(.36, self.off / 100)
            if (now - self.epoch) % (on + off) >= on:
                return BLACK
        return self.rgb

def decode_usb(data, old, now):
    """DS4 USB output report 05, preserve fields not marked valid."""
    if len(data) < 11 or data[0] != 5:
        return old
    flags = data[1]
    result = old
    if flags & 2:
        result = replace(result, rgb=tuple(data[6:9]))
    if flags & 4:
        on, off = data[9:11]
        if (on, off) != (result.on, result.off):
            result = replace(result, on=on, off=off, epoch=now)
    return result

class Capture:
    def __init__(self, log=None):
        self.lock = threading.Lock()
        self.light = None
        self.log = log

    def record(self, source, rgb=None, raw=None, motors=None):
        now = time.monotonic()
        with self.lock:
            previous = self.light
            if raw is not None:
                if len(raw) >= 11 and raw[0] == 5 and raw[1] & 6:
                    self.light = decode_usb(raw, previous or Light(epoch=now), now)
            elif rgb is not None:
                self.light = Light(rgb=rgb, epoch=now)
            changed = previous is None or (
                self.light is not None and previous is not None and
                (self.light.rgb, self.light.on, self.light.off) !=
                (previous.rgb, previous.on, previous.off))
            if changed and self.light is not None:
                print(f"Lightbar {self.light.rgb}; blink {self.light.on * 10}/{self.light.off * 10} ms",
                      flush=True)
            if self.log:
                row = {"time": time.time(), "source": source,
                       "rgb": rgb, "motors": motors, "raw": raw.hex() if raw else None}
                self.log.write(json.dumps(row) + "\n")

    def snapshot(self):
        with self.lock:
            return self.light

def send_rgb(url, token, rgb):
    req = urllib.request.Request(url.rstrip("/") + "/sync",
                                 data=("rgb %d %d %d" % rgb).encode("ascii"),
                                 headers={"Content-Type": "text/plain", "X-MRSync": token},
                                 method="POST")
    with urllib.request.urlopen(req, timeout=1.5) as response:
        response.read(1024)

def sender(capture, stop, url, token):
    last = None
    last_time = -10
    while not stop.wait(.04):
        light = capture.snapshot()
        if light is None:
            continue
        now = time.monotonic()
        rgb = light.visible(now)
        if now - last_time < .18 or (rgb == last and now - last_time < .8):
            continue
        try:
            send_rgb(url, token, rgb)
            last = rgb
        except Exception as exc:
            print(f"MRStar connection: {exc}", file=sys.stderr)
            stop.wait(.6)
        last_time = time.monotonic()

def raw_function():
    # Optional newer ViGEmClient export. Older bundled DLLs lack it.
    from vgamepad.win import vigem_client
    dll = getattr(vigem_client, "vigemClient", None)
    fn = getattr(dll, "vigem_target_ds4_await_output_report_timeout", None)
    if fn is not None:
        fn.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p]
        fn.restype = ctypes.c_uint32
    return fn

def capture_worker(pad, capture, stop, mode):
    def callback(client, target, large_motor, small_motor, led, user_data):
        capture.record("notification", rgb=(led.Red, led.Green, led.Blue),
                       motors=(large_motor, small_motor))
    fn = raw_function() if mode != "rgb" else None
    if fn:
        print("Capture: raw DS4 output reports (including timer flags)", flush=True)
        while not stop.is_set():
            buf = (ctypes.c_ubyte * 64)()
            code = fn(pad._busp, pad._devicep, 100, ctypes.byref(buf))
            if code == SUCCESS:
                capture.record("raw", raw=bytes(buf))
            elif code != TIMEOUT:
                print(f"Raw API returned 0x{code:08x}; trying RGB callback", flush=True)
                break
        if stop.is_set():
            return
    elif mode == "raw":
        print("Raw output API unavailable; trying RGB callback", flush=True)
    print("Capture: RGB notifications (no hardware blink timer)", flush=True)
    pad.register_notification(callback)
    # Let vgamepad's destructor unregister and free the target only after
    # input loop and these worker threads have stopped.
    stop.wait()

def axis_byte(v):
    return max(0, min(255, round((v + 32768) * 255 / 65535)))

def trigger_byte(v):
    return max(0, min(255, round(v * 255 / 32767)))

def dpad_name(up, down, left, right):
    vertical = int(bool(down)) - int(bool(up))
    horizontal = int(bool(right)) - int(bool(left))
    return {(0, 0): "NONE", (-1, 0): "NORTH", (-1, 1): "NORTHEAST",
            (0, 1): "EAST", (1, 1): "SOUTHEAST", (1, 0): "SOUTH",
            (1, -1): "SOUTHWEST", (0, -1): "WEST", (-1, -1): "NORTHWEST"}[vertical, horizontal]

def forward_inputs(pg, vg, controller, pad, stop):
    buttons = [
        ("A", "CROSS"), ("B", "CIRCLE"), ("X", "SQUARE"), ("Y", "TRIANGLE"),
        ("LEFTSHOULDER", "SHOULDER_LEFT"), ("RIGHTSHOULDER", "SHOULDER_RIGHT"),
        ("LEFTSTICK", "THUMB_LEFT"), ("RIGHTSTICK", "THUMB_RIGHT"),
        ("BACK", "SHARE"), ("START", "OPTIONS"),
    ]
    btn = lambda name: controller.get_button(getattr(pg, "CONTROLLER_BUTTON_" + name))
    axis = lambda name: controller.get_axis(getattr(pg, "CONTROLLER_AXIS_" + name))
    previous = None
    while not stop.wait(.008):
        pg.event.get()
        if not controller.attached():
            raise RuntimeError("Physical controller disconnected; restart to select another")
        axes = tuple(axis(a) for a in ("LEFTX", "LEFTY", "RIGHTX", "RIGHTY", "TRIGGERLEFT", "TRIGGERRIGHT"))
        pressed = tuple(btn(a) for a, _ in buttons)
        direction = dpad_name(*(btn("DPAD_" + s) for s in ("UP", "DOWN", "LEFT", "RIGHT")))
        guide = btn("GUIDE")
        touchpad_id = getattr(pg, "CONTROLLER_BUTTON_TOUCHPAD", None)
        touch = controller.get_button(touchpad_id) if touchpad_id is not None else False
        state = axes, pressed, direction, guide, touch
        if state == previous:
            continue
        previous = state
        pad.reset()
        for active, (_, target) in zip(pressed, buttons):
            if active:
                pad.press_button(button=getattr(vg.DS4_BUTTONS, "DS4_BUTTON_" + target))
        for active, special in [(guide, "PS"), (touch, "TOUCHPAD")]:
            if active:
                pad.press_special_button(special_button=getattr(vg.DS4_SPECIAL_BUTTONS, "DS4_SPECIAL_BUTTON_" + special))
        pad.directional_pad(direction=getattr(vg.DS4_DPAD_DIRECTIONS, "DS4_BUTTON_DPAD_" + direction))
        pad.left_joystick(x_value=axis_byte(axes[0]), y_value=axis_byte(axes[1]))
        pad.right_joystick(x_value=axis_byte(axes[2]), y_value=axis_byte(axes[3]))
        for value, side in [(axes[4], "LEFT"), (axes[5], "RIGHT")]:
            trigger = trigger_byte(value)
            getattr(pad, side.lower() + "_trigger")(value=trigger)
            if trigger > 0:
                pad.press_button(button=getattr(vg.DS4_BUTTONS, "DS4_BUTTON_TRIGGER_" + side))
        pad.update()

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--url", help="ESP32 LAN URL, e.g. http://10.0.0.42")
    p.add_argument("--controller", type=int, default=0)
    p.add_argument("--list", action="store_true", help="list SDL-mapped physical controllers")
    p.add_argument("--lightbar-only", action="store_true", help="virtual pad without input forwarding")
    p.add_argument("--capture", choices=("auto", "rgb", "raw"), default="auto")
    p.add_argument("--log", help="append DS4 output to a JSONL file")
    p.add_argument("--test-rgb", nargs=3, type=int, metavar=("R", "G", "B"))
    args = p.parse_args()
    token = os.environ.get("MRSYNC_TOKEN")
    if not args.list and (not args.url or not token):
        p.error("--url and MRSYNC_TOKEN required")
    if args.test_rgb is not None:
        if any(not 0 <= v <= 255 for v in args.test_rgb):
            p.error("RGB values must be 0..255")
        send_rgb(args.url, token, tuple(args.test_rgb))
        print("ESP32 accepted test color; verify visually within three seconds")
        return
    if sys.platform != "win32":
        p.error("Windows required for virtual DS4 capture")
    os.environ.setdefault("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")
    import pygame as pg
    from pygame._sdl2 import controller as sdl
    pg.display.init()
    pg.joystick.init()
    sdl.init()
    if args.list:
        for i in range(sdl.get_count()):
            print(i, sdl.name_forindex(i), "(mapped)" if sdl.is_controller(i) else "(unmapped)")
        pg.quit()
        return
    physical = None
    if not args.lightbar_only:
        if not 0 <= args.controller < sdl.get_count() or not sdl.is_controller(args.controller):
            p.error("Choose a mapped physical device from --list")
        physical = sdl.Controller(args.controller)  # select BEFORE creating virtual DS4
        print("Physical controller:", sdl.name_forindex(args.controller))
    import vgamepad as vg
    stop = threading.Event()
    log = open(args.log, "a", encoding="utf-8", buffering=1) if args.log else None
    capture = Capture(log)
    pad = vg.VDS4Gamepad()
    def receive():
        try:
            capture_worker(pad, capture, stop, args.capture)
        except Exception as exc:
            print("Lightbar capture failed:", exc, file=sys.stderr)
            stop.set()
    rx = threading.Thread(target=receive, name="DS4 output")
    tx = threading.Thread(target=sender, args=(capture, stop, args.url, token), name="MRStar sender")
    try:
        rx.start()
        tx.start()
        print("Virtual DS4 ready. Start game now; waiting for game output.")
        if physical is not None:
            forward_inputs(pg, vg, physical, pad, stop)
        else:
            while not stop.wait(.1):
                pg.event.get()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        rx.join()
        tx.join()
        pad.reset()
        pad.update()
        del pad
        if physical is not None:
            physical.quit()
        pg.quit()
        if log:
            log.close()

if __name__ == "__main__":
    main()
