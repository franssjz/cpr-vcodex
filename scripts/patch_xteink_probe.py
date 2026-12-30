"""Check for X3 peripherals before reading registers on the shared C3 firmware."""

from pathlib import Path


PRESENCE_CHECK = """// A register read from an absent device logs an I2C error on Arduino 3.3.
// An empty transaction uses i2c_master_probe instead. Only skip the read
// after two address NACKs. Keep normal reads and diagnostics on bus errors.
bool addressMissing(uint8_t addr) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission(true) != 2) return false;
  }
  return true;
}

"""


def guard_register_reads(source):
    # These functions belong exclusively to the SDK's C3 fingerprint.
    # Leave the two passes, register validation and pin cleanup to FreeInk.
    read8 = "bool readReg8(uint8_t addr, uint8_t reg, uint8_t* out) {\n"
    gauge = "bool probeBq27220() {\n"
    if source.count(read8) != 1 or source.count(gauge) != 1:
        raise RuntimeError("Review the FreeInk X3 peripheral probe before building")
    source = source.replace(read8, PRESENCE_CHECK + read8 + "  if (addressMissing(addr)) return false;\n")
    return source.replace(gauge, gauge + "  if (addressMissing(ADDR_BQ27220)) return false;\n")


def patch_detector(env, node):
    upstream = Path(env.subst("$PROJECT_DIR")) / "freeink-sdk/libs/hardware/XteinkDetect/src/XteinkDetect.cpp"
    if Path(node.srcnode().get_abspath()).resolve() != upstream.resolve():
        return node
    patched = guard_register_reads(upstream.read_text(encoding="utf-8"))
    target = Path(env.subst("$BUILD_DIR")) / "patched/XteinkDetect.cpp"
    if not target.is_file() or target.read_text(encoding="utf-8") != patched:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(patched, encoding="utf-8")
    return env.File(str(target))


if "Import" in globals():
    Import("env")
    if env.BoardConfig().get("build.mcu") == "esp32c3":
        env.AddBuildMiddleware(patch_detector, "*XteinkDetect.cpp")
