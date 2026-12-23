"""Offline check that the portable preset builds and runs every required headless test."""

import importlib.util
import json
from pathlib import Path
import re
import unittest

SCRIPT = Path(__file__).with_name("check-headless.py")
SPEC = importlib.util.spec_from_file_location("check_headless", SCRIPT)
headless = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(headless)


class PortablePresetTests(unittest.TestCase):
    def test_preset_covers_every_required_test(self):
        presets = json.loads((headless.ROOT / "CMakePresets.json").read_text(encoding="utf-8"))

        def preset(kind):
            return next(item for item in presets[kind] if item["name"] == "ge-portable")

        pattern = re.compile(preset("testPresets")["filter"]["include"]["name"])
        self.assertEqual([], [name for name in sorted(headless.EXPECTED_TESTS) if not pattern.search(name)])
        # The command-line case runs the portable application itself, and the package test is a script.
        targets = headless.EXPECTED_TESTS - {"GraphicsEngineWorkbenchPortableCliTests", headless.PACKAGE_TEST}
        self.assertEqual(set(), targets - set(preset("buildPresets")["targets"]))


if __name__ == "__main__":
    unittest.main()
