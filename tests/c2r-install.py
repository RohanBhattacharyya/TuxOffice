# SPDX-License-Identifier: LGPL-2.1-or-later
"""Test add-on deployment plans without Office or network access."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "lib"))
import c2rfetch


class InstallPlan(unittest.TestCase):
    def setUp(self):
        self.config = ET.parse(ROOT / "config/m365-apps.xml").getroot()

    def test_fresh_install_selections(self):
        for choices in ([], ["ProjectProRetail"], ["VisioProRetail"], ["ProjectProRetail", "VisioProRetail"]):
            with self.subTest(choices=choices):
                config = ET.fromstring(ET.tostring(self.config))
                add, channel, bits, version, languages, products = c2rfetch.prepare(config, choices, {})
                self.assertEqual(products, ["O365ProPlusRetail", *choices])
                self.assertEqual((channel, bits, version, languages), ("Current", "64", None, ["en-us"]))
                self.assertEqual(len(add.findall("Product/ExcludeApp")), 5)

    def test_existing_office_uses_its_channel_and_build(self):
        installed = {
            "AudienceId": c2rfetch.CHANNELS["MonthlyEnterprise"],
            "Platform": "x64",
            "VersionToReport": "16.0.20527.20088",
        }
        choices = ["ProjectProRetail", "VisioProRetail", "ProjectProRetail"]
        _, channel, bits, version, languages, products = c2rfetch.prepare(self.config, choices, installed)
        self.assertEqual(products, choices[:2])
        self.assertEqual((channel, bits, version, languages),
                         ("MonthlyEnterprise", "64", "16.0.20527.20088", ["en-us"]))
        self.assertIsNone(self.config.find("Updates"))

    def test_custom_multiline_configuration(self):
        config = ET.fromstring("""
          <Configuration>
            <Add
                Version="16.0.20527.20088"
                Channel="MonthlyEnterprise">
              <Product ID="VisioProRetail">
                <Language ID="en-us" />
                <Language ID="fr-fr" />
              </Product>
            </Add>
          </Configuration>
        """)
        self.assertEqual(c2rfetch.prepare(config, [], {})[1:],
                         ("MonthlyEnterprise", "64", "16.0.20527.20088", ["en-us", "fr-fr"], ["VisioProRetail"]))

    def test_latest_accepts_channel_name_from_release_service(self):
        with patch.object(c2rfetch.subprocess, "run") as run:
            run.return_value.stdout = b'[{"channelId":"Current","latestVersion":"16.0.20625.20174"}]'
            self.assertEqual(c2rfetch.latest("Current"), "16.0.20625.20174")

    def test_interrupted_download_is_resumed(self):
        url = "https://officecdn.microsoft.com/test"
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "stream.dat"
            partial = target.with_suffix(".dat.part")
            with patch.object(c2rfetch.subprocess, "run") as run:
                partial.write_bytes(b"partial")
                run.side_effect = subprocess.CalledProcessError(18, "curl")
                with self.assertRaises(subprocess.CalledProcessError):
                    c2rfetch.fetch(url, target)
                self.assertFalse(target.exists())
                self.assertEqual(partial.read_bytes(), b"partial")
                run.side_effect = None
                c2rfetch.fetch(url, target)
                self.assertEqual(target.read_bytes(), b"partial")
                self.assertFalse(partial.exists())
                self.assertEqual(run.call_args.args[0][-4:], ["-", "-o", partial, url])


if __name__ == "__main__":
    unittest.main()
