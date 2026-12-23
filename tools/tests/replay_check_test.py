import importlib.util
import json
import struct
import tempfile
import unittest
from pathlib import Path

CHECK = Path(__file__).resolve().parents[1] / "check"
spec = importlib.util.spec_from_file_location("replay_check", CHECK / "replay_check.py")
replay = importlib.util.module_from_spec(spec)
spec.loader.exec_module(replay)


class ReplaySceneSaveTest(unittest.TestCase):
    def test_career_and_settings(self):
        with tempfile.TemporaryDirectory() as temp:
            save = Path(temp)
            replay.prepare_save("t", {"career": ["1:26:Late:2"], "played": "2026-01-01T12:00",
                                      "settings": "[controls]\nbalance_board = true\n"}, save)
            data = (save / replay.SAVE_GAMES).read_bytes()
            at = 8 + 0xC48
            self.assertEqual(struct.unpack_from(">I", data, at)[0], 26)
            self.assertEqual(struct.unpack_from(">I", data, at + 8)[0], 2)
            # Last played: noon on 2026-01-01, in the console's ticks from 2000.
            days = 365 * 26 + 7  # (2000, 2004, ..., 2024 were leap years)
            self.assertEqual(struct.unpack_from(">q", data, at + 0xBD8)[0], (days * 86400 + 12 * 3600) * 60_750_000)
            self.assertIn("balance_board = true", (save / "punchout.ini").read_text(encoding="utf-8"))

    def test_plain_scene_leaves_the_save(self):
        with tempfile.TemporaryDirectory() as temp:
            replay.prepare_save("t", {"retraces": 1}, Path(temp))
            self.assertFalse((Path(temp) / replay.SAVE_GAMES).exists())
            self.assertFalse((Path(temp) / "punchout.ini").exists())

    def test_scenes_are_well_formed(self):
        scenes = json.loads((CHECK / "replay_scenes.json").read_text(encoding="utf-8"))
        for name, scene in scenes.items():
            if name.startswith("_"):
                continue
            self.assertGreater(scene["retraces"], 0, name)
            for profile in scene.get("career", []):
                slot, progress, *_ = profile.split(":")
                self.assertTrue(0 <= int(slot) < 6 and 0 <= int(progress) <= 26, name)
            last = 0.0
            for press in filter(None, scene.get("input", "").split(",")):
                button, at = press.split("@")
                self.assertIn(button, {"Up", "Down", "Left", "Right", "A", "B", "X", "Y", "Start", "Back"}, name)
                self.assertGreaterEqual(float(at) + 1e-9, 0.0)
                last = max(last, float(at))
            self.assertLess(last * 60, scene["retraces"], f"{name}: a press after the scene ends")


if __name__ == "__main__":
    unittest.main()
