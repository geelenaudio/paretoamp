#!/usr/bin/env python3
"""Pin-validator tests for the Docker custom builder."""
from __future__ import annotations

import unittest

from custom_build import BOARDS, deep_merge, validate


def cfg_for(env: str, **overrides):
    data = deep_merge(BOARDS[env]["defaults"], overrides)
    data["base_env"] = env
    return data


class ValidatorTests(unittest.TestCase):
    def test_official_maps_are_valid(self):
        for env in BOARDS:
            errors, _warnings = validate(cfg_for(env))
            self.assertEqual(errors, [], env)

    def test_amped_encoder_on_amp_pin_is_rejected(self):
        errors, _warnings = validate(
            cfg_for("amped-esp32-idf", encoder={"enabled": True, "a": 32, "b": 33, "sw": 13})
        )
        self.assertTrue(any("GPIO 13" in err for err in errors))

    def test_flash_pin_is_rejected(self):
        errors, _warnings = validate(cfg_for("amped-esp32-idf", i2s={"bck": 6, "ws": 25, "data": 22}))
        self.assertTrue(any("GPIO 6" in err for err in errors))

    def test_s3_usb_pin_is_rejected(self):
        errors, _warnings = validate(cfg_for("amped-esp32s3-idf", amp_en=19))
        self.assertTrue(any("GPIO 19" in err for err in errors))

    def test_louder_s3_buttons_on_i2s_pins_are_rejected(self):
        errors, _warnings = validate(
            cfg_for(
                "louder-esp32s3-idf",
                media_buttons={"enabled": True, "prev": 16, "pause": 17, "next": 18},
            )
        )
        self.assertTrue(errors)

    def test_gpio35_warns_about_external_pullup(self):
        errors, warnings = validate(cfg_for("louder-esp32-idf"))
        self.assertEqual(errors, [])
        self.assertTrue(any("GPIO 35" in warn for warn in warnings))


if __name__ == "__main__":
    unittest.main()
