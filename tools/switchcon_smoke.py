#!/usr/bin/env python3
"""Exercise UARTSwitchCon's legacy ESP32 handshake and controller reports."""

import argparse
import time


def packet(face_buttons=0):
    payload = bytes((0, face_buttons, 8, 128, 128, 128, 128, 0))
    crc = 0
    for byte in payload:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ (0x07 if crc & 0x80 else 0)) & 0xFF
    return payload + bytes((crc,))


def expect(port, expected):
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        if port.read(1) == bytes((expected,)):
            return
    raise TimeoutError(f"No 0x{expected:02X} response")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="Serial port, e.g. COM5 or /dev/ttyUSB0")
    parser.add_argument("--tap-a", action="store_true", help="Send a 150 ms A tap")
    args = parser.parse_args()
    try:
        import serial
    except ImportError:
        parser.exit(1, "Install pyserial with python -m pip install pyserial\n")

    try:
        with serial.Serial(args.port, 19200, timeout=0.1, write_timeout=1) as port:
            time.sleep(1)
            port.reset_input_buffer()
            for request, response in ((0xFF, 0xFF), (0x33, 0xCC), (0xCC, 0x33)):
                port.write(bytes((request,)))
                expect(port, response)
            print("UART handshake passed.")
            port.write(packet())
            expect(port, 0x90)
            print("Firmware is emitting controller reports.")
            if args.tap_a:
                try:
                    port.write(packet(face_buttons=0x04))
                    time.sleep(0.15)
                finally:
                    port.write(packet())
                print("Sent A and neutral. Check the Switch input test for the mapped button.")
    except (serial.SerialException, TimeoutError) as error:
        parser.exit(1, f"{error}. Check the port and pairing. Reset the ESP32 before retrying.\n")


if __name__ == "__main__":
    main()
