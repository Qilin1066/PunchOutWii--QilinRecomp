import importlib.util
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

MODULE = Path(__file__).resolve().parents[1] / "check" / "save_fixture.py"
spec = importlib.util.spec_from_file_location("save_fixture", MODULE)
fixture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fixture)


class SaveFixtureTest(unittest.TestCase):
    def test_size_and_crc(self):
        data = fixture.build([(1, 13, "Defender", 3)])
        self.assertEqual(len(data), 0x5620)
        self.assertEqual(struct.unpack_from(">I", data, 0)[0], zlib.crc32(data[8:0x5600]))
        self.assertEqual(struct.unpack_from(">I", data, 4)[0], 0)

    def test_profile_fields(self):
        data = fixture.build([(2, 26, "Late", 1)])
        at = 8 + 2 * 0xC48
        self.assertEqual(struct.unpack_from(">III", data, at), (26, 15, 1))
        self.assertEqual(data[at + 0xBE0:at + 0xBE8].decode("utf-16-be"), "Late")
        self.assertEqual(struct.unpack_from(">i", data, at + 0xC34)[0], 0)
        empty = 8 + 0xC48
        self.assertEqual(data[empty + 0xBE0:empty + 0xBF0].decode("utf-16-be"), "New Game")
        self.assertEqual(struct.unpack_from(">i", data, empty + 0xC34)[0], -1)

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp) / "save_games"
            subprocess.run([sys.executable, str(MODULE), str(out), "--profile", "0:4:Major"], check=True)
            self.assertEqual(struct.unpack_from(">I", out.read_bytes(), 8)[0], 4)
            bad = subprocess.run([sys.executable, str(MODULE), str(out), "--profile", "6:4:x"], capture_output=True)
            self.assertNotEqual(bad.returncode, 0)


if __name__ == "__main__":
    unittest.main()
