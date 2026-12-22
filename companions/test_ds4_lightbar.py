import io
import json
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from threading import Thread
from ds4_lightbar import Light, Capture, decode_usb, axis_byte, trigger_byte, dpad_name, send_rgb

class TestDS4(unittest.TestCase):
    def test_rgb_only_preserves_blink(self):
        old = Light((1,2,3), 30, 40, 0)
        data = bytes([5,2,0,0,0,0,255,0,10,1,1])
        self.assertEqual(decode_usb(data, old, 1), Light((255,0,10),30,40,0))
    def test_blink_only_preserves_color(self):
        old = Light((5,6,7))
        data = bytes([5,4,0,0,0,0,0,0,0,50,50])
        new = decode_usb(data, old, 2)
        self.assertEqual(new.visible(2.1), (5,6,7))
        self.assertEqual(new.visible(2.6), (0,0,0))
        self.assertEqual(decode_usb(data,new,3).epoch,2)
    def test_motor_only_ignored(self):
        old = Light((1,2,3))
        self.assertIs(decode_usb(bytes([5,1]+[0]*9),old,0),old)
    def test_invalid(self):
        old = Light()
        for data in (b'',bytes([17]+[0]*10),b'\x05\x02'):
            self.assertIs(decode_usb(data,old,0),old)
    def test_axis_and_dpad(self):
        self.assertEqual([axis_byte(i) for i in [-32768,0,32767]],[0,128,255])
        self.assertEqual([trigger_byte(i) for i in [-32768,0,32767]],[0,0,255])
        self.assertEqual(dpad_name(True,False,True,False),'NORTHWEST')
        self.assertEqual(dpad_name(True,True,True,True),'NONE')
    def test_capture_and_log(self):
        f = io.StringIO()
        c = Capture(f)
        c.record("raw",raw=bytes([5,1]+[0]*9))
        self.assertIsNone(c.snapshot())
        c.record("notification",rgb=(1,2,3),motors=(0,0))
        self.assertEqual(c.snapshot().rgb,(1,2,3))
        self.assertEqual(len(f.getvalue().splitlines()),2)
        self.assertEqual(json.loads(f.getvalue().splitlines()[1])["rgb"],[1,2,3])
    def test_http(self):
        output = []
        class Handler(BaseHTTPRequestHandler):
            def do_POST(self):
                output.append((self.path,self.headers['X-MRSync'],self.rfile.read(int(self.headers['Content-Length']))))
                self.send_response(200)
                self.end_headers()
        server = HTTPServer(('127.0.0.1',0), Handler)
        worker = Thread(target=server.serve_forever,daemon=True)
        worker.start()
        try:
            send_rgb(f"http://127.0.0.1:{server.server_port}","test-secret",(0,16,255))
            self.assertEqual(output,[('/sync','test-secret',b'rgb 0 16 255')])
        finally:
            server.shutdown()
            worker.join()
            server.server_close()
if __name__ == "__main__":
    unittest.main()
