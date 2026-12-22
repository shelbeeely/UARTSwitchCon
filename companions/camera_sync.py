"""Local web camera dashboard and authenticated RGB relay for MRStar Sync."""
import argparse
import hmac
import ipaddress
import os
from pathlib import Path
import re
import ssl
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse
from ds4_lightbar import send_rgb

class Mixer:
    def __init__(self):
        self.lock = threading.Lock()
        self.samples = {}
        self.mode = "controller"
    def put(self, source, rgb, now):
        with self.lock:
            self.samples[source] = (now, rgb)
    def choose(self, now):
        with self.lock:
            sources = ("ds4", "camera") if self.mode == "controller" else ("camera",)
            for source in sources:
                when, rgb = self.samples.get(source, (-100, None))
                if rgb is not None and now - when < 3:
                    return source, rgb
            return None, None
    def set_mode(self, mode):
        with self.lock:
            self.mode = mode

def parse_rgb(body):
    match = re.fullmatch(r"rgb ([0-9]{1,3}) ([0-9]{1,3}) ([0-9]{1,3})", body)
    if not match:
        raise ValueError("Expected rgb R G B")
    rgb = tuple(map(int, match.groups()))
    if max(rgb) > 255:
        raise ValueError("RGB must be 0–255")
    return rgb

def relay(mixer, stop, url, token):
    last_rgb, last_sent = None, -10
    while not stop.wait(.18):
        source, rgb = mixer.choose(time.monotonic())
        if rgb is None:
            # Let ESP32's 3-second expiry blank it if sources disappear.
            last_rgb = None
            continue
        if rgb == last_rgb and time.monotonic() - last_sent < .8:
            continue
        try:
            send_rgb(url, token, rgb)
            last_rgb, last_sent = rgb, time.monotonic()
        except Exception as exc:
            print("ESP32:", exc, flush=True)
            stop.wait(.6)

def build_handler(mixer, token):
    html = Path(__file__).with_name("camera_sync.html").read_bytes()
    class Handler(BaseHTTPRequestHandler):
        def reply(self, code, body, ctype="text/plain; charset=utf-8"):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header("Permissions-Policy", "camera=(self), microphone=()")
            self.end_headers()
            self.wfile.write(body)
        def do_GET(self):
            if self.path == "/":
                self.reply(200, html, "text/html; charset=utf-8")
            else:
                self.reply(404, b"Not found")
        def do_POST(self):
            if not hmac.compare_digest(self.headers.get("X-MRSync", "").encode(), token.encode()):
                return self.reply(403, b"Invalid token")
            if self.path not in ("/camera", "/sync", "/mode"):
                return self.reply(404, b"Not found")
            try:
                n = int(self.headers.get("Content-Length", "0"))
                if not 1 <= n <= 40:
                    raise ValueError("Invalid length")
                body = self.rfile.read(n).decode("ascii")
                if self.path == "/mode":
                    if body not in ("controller", "camera"):
                        raise ValueError("Invalid mode")
                    mixer.set_mode(body)
                else:
                    mixer.put("camera" if self.path == "/camera" else "ds4",
                              parse_rgb(body), time.monotonic())
                source, _ = mixer.choose(time.monotonic())
                self.reply(200, (source or "idle").encode())
            except (ValueError, UnicodeError):
                self.reply(400, b"Invalid request")
        def log_message(self, *args):
            pass
    return Handler

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--url", required=True, help="ESP32 LAN URL")
    p.add_argument("--listen", default="127.0.0.1", help="LAN IP for phone access")
    p.add_argument("--port", type=int, default=8765)
    p.add_argument("--cert")
    p.add_argument("--key")
    args = p.parse_args()
    token = os.getenv("MRSYNC_TOKEN")
    if not token:
        p.error("Set MRSYNC_TOKEN")
    parsed = urlparse(args.url)
    if parsed.scheme != "http" or not parsed.hostname:
        p.error("Use the ESP32's http:// LAN address")
    if bool(args.cert) != bool(args.key):
        p.error("Specify both --cert and --key")
    # Non-loopback camera access needs trusted HTTPS.
    try:
        local = ipaddress.ip_address(args.listen).is_loopback
    except ValueError:
        local = args.listen == "localhost"
    if not local and not args.cert:
        p.error("Remote camera access requires --cert and --key (trusted HTTPS)")
    mixer = Mixer()
    server = ThreadingHTTPServer((args.listen, args.port), build_handler(mixer, token))
    if args.cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(args.cert, args.key)
        server.socket = ctx.wrap_socket(server.socket, server_side=True)
    stop = threading.Event()
    worker = threading.Thread(target=relay, args=(mixer, stop, args.url, token), daemon=True)
    worker.start()
    print(f"Open {'https' if args.cert else 'http'}://{args.listen}:{args.port}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        stop.set()
        worker.join()

if __name__ == "__main__":
    main()
