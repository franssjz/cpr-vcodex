"""Use matching dev builds or pass --release for the two distribution builds."""
import hashlib
import runpy
import sys
import types
from unittest.mock import patch
import unittest

from bench import HERE, SLOT, TAG, application, check_pair, check_table, digest

BUILD = HERE.parents[2] / ".pio/build"
RELEASE = "--release" in sys.argv
if RELEASE:
    sys.argv.remove("--release")
PRO = BUILD / ("x4pro-gh_release" if RELEASE else "x4pro")
C3 = BUILD / ("gh_release" if RELEASE else "default")
IMAGE = (PRO/"firmware.bin").read_bytes()
TABLE = (PRO/"partitions.bin").read_bytes()


class Inputs(unittest.TestCase):
    def test_pro_targets_are_compile_only(self):
        root = HERE.parents[2]
        ini = (root/"platformio.ini").read_text(encoding="utf-8")
        for profile in ("x4pro", "x4pro-gh_release", "x4pro-gh_release_rc", "default", "gh_release"):
            section = ini.split("[env:"+profile+"]", 1)[1].split("\n[", 1)[0]
            self.assertEqual("pre:scripts/pro_compile_only.py" in section, profile.startswith("x4pro"))
        # No PlatformIO invocation or device discovery. Run the pre-script
        # with just the SCons targets that would have been requested.
        script = types.ModuleType("SCons.Script")
        with patch.dict(sys.modules, {"SCons": types.ModuleType("SCons"), "SCons.Script": script}):
            for target in ("upload", "uploadfs", "uploadfsota", "erase", "nobuild", "flash", "uploadxyz"):
                script.COMMAND_LINE_TARGETS = ["buildprog", target]
                with self.assertRaisesRegex(RuntimeError, "compile-only"):
                    runpy.run_path(str(root/"scripts/pro_compile_only.py"))
            for target in ([], ["buildprog"], ["size"], ["clean"]):
                script.COMMAND_LINE_TARGETS = target
                runpy.run_path(str(root/"scripts/pro_compile_only.py"))

    def test_build(self):
        check_table(TABLE)
        application(IMAGE, digest(IMAGE))

    def test_installed_layout(self):
        small = (C3/"partitions.bin").read_bytes()
        self.assertEqual(check_table(small, installed=True), 0x640000)
        self.assertEqual(check_table(TABLE, installed=True), SLOT)
        self.assertLessEqual(len(IMAGE), 0x640000)
        with self.assertRaisesRegex(ValueError, "layout"):
            check_table(small)
        mixed = bytearray(TABLE)
        mixed[64:96] = small[64:96]
        mixed[208:224] = hashlib.md5(mixed[:192]).digest()
        with self.assertRaisesRegex(ValueError, "layout"):
            check_table(mixed, installed=True)

    def test_identical_recovery(self):
        with self.assertRaisesRegex(ValueError, "same image"):
            check_pair(IMAGE, IMAGE, digest(IMAGE), digest(IMAGE))

    def test_untrusted_sha(self):
        with self.assertRaisesRegex(ValueError, "external digest"):
            application(IMAGE, "0"*64)

    def test_c3(self):
        other = (C3/"firmware.bin").read_bytes()
        with self.assertRaisesRegex(ValueError, "ESP32-S3 header"):
            application(other, digest(other))

    def test_merged(self):
        merged = (PRO/"firmware.factory.bin").read_bytes()
        with self.assertRaises(ValueError):
            application(merged, digest(merged))

    def test_overflow(self):
        with self.assertRaisesRegex(ValueError, "size"):
            application(bytes(SLOT+1), "")

    def test_truncated(self):
        with self.assertRaisesRegex(ValueError, "trailer"):
            application(IMAGE[:-1], digest(IMAGE[:-1]))

    def test_modified_segment(self):
        data = bytearray(IMAGE)
        data[1024] ^= 1
        data[-32:] = hashlib.sha256(data[:-32]).digest()
        with self.assertRaisesRegex(ValueError, "checksum"):
            application(data, digest(data))

    def test_wrong_board(self):
        data = bytearray(IMAGE)
        pos = data.index(TAG)
        data[pos+20] ^= 1
        data[pos+21] ^= 1
        data[-32:] = hashlib.sha256(data[:-32]).digest()
        with self.assertRaisesRegex(ValueError, "board tag"):
            application(data, digest(data))

    def test_wrong_slot(self):
        table = bytearray(TABLE)
        table[3*32+6] ^= 1
        table[208:224] = hashlib.md5(table[:192]).digest()
        with self.assertRaisesRegex(ValueError, "layout"):
            check_table(table)

    def test_damaged_table(self):
        with self.assertRaisesRegex(ValueError, "footer"):
            check_table(TABLE[:-1]+b"\0")


if __name__ == "__main__":
    unittest.main(verbosity=2)
