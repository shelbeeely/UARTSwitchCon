import unittest
from camera_sync import Mixer, parse_rgb
class CameraTests(unittest.TestCase):
    def test_priority_and_expiration(self):
        m=Mixer()
        m.put("camera",(1,2,3),100)
        m.put("ds4",(4,5,6),101)
        self.assertEqual(m.choose(102),("ds4",(4,5,6)))
        m.set_mode("camera")
        self.assertEqual(m.choose(102),("camera",(1,2,3)))
        m.set_mode("controller")
        m.put("camera",(7,8,9),104)
        self.assertEqual(m.choose(104),("camera",(7,8,9)))
        self.assertEqual(m.choose(107),(None,None))
    def test_parse(self):
        self.assertEqual(parse_rgb("rgb 0 255 19"),(0,255,19))
        for invalid in ["rgb 0 256 0","wanted 1","rgb -1 0 0","rgb 1 2 3 4"]:
            with self.assertRaises(ValueError):parse_rgb(invalid)
if __name__=="__main__":unittest.main()
