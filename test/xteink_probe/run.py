"""Compare the C3 build overlay with the pinned SDK."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "scripts"))
from patch_xteink_probe import guard_register_reads

tests = Path(__file__).resolve().parent
hardware = root / "freeink-sdk/libs/hardware"
sdk = hardware / "XteinkDetect"
host = sdk / "test/host"
source = sdk / "src/XteinkDetect.cpp"
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    original = source.read_text(encoding="utf-8")
    patched = out / source.name
    patched.write_text(guard_register_reads(original), encoding="utf-8")
    # Give the reference translation unit its own namespace but share SDK types.
    baseline = out / "reference.cpp"
    namespace = """namespace original {
using namespace freeink;
XteinkVerdict detectXteinkVerdict(uint8_t* = nullptr, uint8_t* = nullptr);
X3DisplayVerdict detectX3DisplayController(uint8_t* = nullptr, uint8_t* = nullptr);
"""
    baseline.write_text(original.replace("namespace freeink {", namespace, 1), encoding="utf-8")
    flags = ["-DFREEINK_DEVICE_X3=1", "-DFREEINK_DEVICE_X4=1"]
    for display in (False, True):
        units = [patched]
        if not display:
            units.append(baseline)
        units.append(host / "test_display_probe.cpp" if display else tests / "ProbeTest.cpp")
        cmd = ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-ffunction-sections", "-Wl,--gc-sections",
               *flags, "-I", tests, "-I", host / "stubs", "-I", hardware / "BoardConfig/include",
               "-I", sdk / "include", *units, "-o", out / "test"]
        subprocess.run(cmd, check=True)
        subprocess.run([out / "test"], check=True)
