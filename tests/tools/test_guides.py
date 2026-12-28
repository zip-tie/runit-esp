"""The guides of the device types have one form (tools/package/guide.md, "The guide"), wherever their driver is."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GUIDES = {path: path.read_text(encoding="utf-8") for where in ("components/devices/**", "packages/*") for path in ROOT.glob(f"{where}/guide.html")}


class Guides(unittest.TestCase):
    def test_a_guide_starts_with_the_wiring(self):
        for path, text in GUIDES.items():
            self.assertRegex(text, r"\A<h1>[^<]+</h1>\n\n<h2>Wiring</h2>\n", path)

    def test_the_same_parts_have_the_same_headings_in_the_same_order(self):
        for path, text in GUIDES.items():
            named = [h for h in re.findall(r"<h2>(.*?)</h2>", text) if h in ("Wiring", "First steps", "When it does not work")]
            self.assertEqual(["Wiring", "First steps", "When it does not work"], named, path)

    def test_a_part_with_a_drawing_is_shown_before_the_table_of_its_pins(self):
        for path, text in GUIDES.items():
            drawn = any(path.parent.glob("part_*.json"))
            self.assertEqual(drawn, "<h2>Wiring</h2>\n<figure data-part></figure>\n<table>" in text, path)
            self.assertEqual(drawn, "<tr data-pin=" in text, path)

    def test_every_part_with_a_drawing_has_a_guide(self):
        drawings = [*ROOT.glob("components/devices/**/part_*.json"), *ROOT.glob("packages/*/part_*.json")]
        self.assertEqual([], [p.name for p in drawings if not (p.parent / "guide.html").is_file()])


if __name__ == "__main__":
    unittest.main()
