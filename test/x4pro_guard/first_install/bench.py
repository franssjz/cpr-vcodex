"""Local-only X4 Pro first-install study. Never produces a flashable file."""
import argparse
import ctypes
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
NEW, PENDING, VALID, INVALID, ABORTED = range(5)
UNDEFINED = 0xffffffff
sys.path.insert(0, str(HERE.parents[2] / "scripts"))
from pro_image import SLOT, TAG, application, check_table, digest, require


def check_pair(candidate, backup, sha, previous_sha):
    require(sha != previous_sha, "same image")
    application(candidate, sha)
    application(backup, previous_sha)


def function(source, name):
    # Only top-level definitions, terminated by a closing brace in column zero.
    found = re.findall(r"^[\w *]+\b"+name+r"\([^;{}]*\)\s*\{.*?^\}", source, re.M | re.S)
    require(len(found) == 1, "unexpected SDK definition for "+name)
    return found[0]


def compile_profiles(idf, tmp):
    version = (idf / "version.txt").read_text().strip()
    require(version == "5.5.5", "recheck the adapters against this SDK revision")
    folder = idf / "components/bootloader_support"
    header = (folder/"include/esp_flash_partitions.h").read_text()
    common = (folder/"src/bootloader_common_loader.c").read_text()
    utility = (folder/"src/bootloader_utility.c").read_text()
    start = header.rindex("typedef enum", 0, header.index("ESP_OTA_IMG_NEW"))
    end = header.index("} esp_ota_select_entry_t;", start)+len("} esp_ota_select_entry_t;")
    parts = [header[start:end]]
    for name in ("ota_select_crc", "ota_select_invalid", "ota_select_valid", "select_otadata",
                 "get_active_otadata"):
        parts.append(function(common, "bootloader_common_"+name))
    for name in ("bootloader_common_read_otadata", "index_to_partition", "log_invalid_app_partition",
                 "write_otadata", "check_anti_rollback", "bootloader_utility_get_selected_boot_partition",
                 "set_actual_ota_seq", "bootloader_utility_load_boot_image"):
        parts.append(function(utility, name))
    selected = "\n".join(parts)
    print("ESP-IDF", version, "selection source SHA-256", digest(selected.encode()))
    (tmp/"idf_selection.inc").write_text(selected)
    for rollback in (False, True):
        lib = tmp / ("rollback.so" if rollback else "plain.so")
        flags = ["-DCONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=1"] if rollback else []
        subprocess.run(["cc", "-std=gnu11", "-O2", "-fPIC", "-shared", "-Werror", *flags,
                        "-I", str(tmp), str(HERE/"loader.c"), "-lz", "-o", str(lib)], check=True)
        boot = ctypes.CDLL(str(lib)).boot_once
        boot.argtypes = [ctypes.POINTER(ctypes.c_ubyte), ctypes.c_int, ctypes.c_int, ctypes.c_uint]
        boot.restype = ctypes.c_int
        yield rollback, boot


def record(seq, state):
    raw = struct.pack("<I", seq)
    return raw + b"\xff"*20 + struct.pack("<II", state, zlib.crc32(raw, UNDEFINED))


def compile_app(tmp):
    root = HERE.parents[2]
    output = tmp / "app.so"
    subprocess.run(["c++", "-std=c++17", "-O1", "-fPIC", "-shared", "-Wl,--no-undefined",
                    "-DFREEINK_DEVICE_X4PRO=1", "-I", str(HERE.parent), "-I", str(root/"src"),
                    "-I", str(root/"test/reader_regressions/fakes"), str(HERE/"app.cpp"), str(root/"src/network/FirmwareBoardTag.cpp"), "-lz",
                    "-o", str(output)], check=True)
    app = ctypes.CDLL(str(output)).first_boot
    app.argtypes = [ctypes.c_int, ctypes.c_uint, ctypes.c_bool, ctypes.c_int, ctypes.POINTER(ctypes.c_ubyte), ctypes.c_uint]
    app.restype = ctypes.c_int
    def invoke(size, slot, state, backup, event, data=None):
        sectors = None if data is None else (ctypes.c_ubyte*8192).from_buffer(data)
        return app(slot, state, backup, event, sectors, size)
    return invoke


def simulate(rollback, boot, origin, invoke, swapped, slot_size):
    def app(*args):
        return invoke(slot_size, *args)
    new = 1-origin
    # Selector sectors need not correspond to application indices.
    old_offset, new_offset = (new*4096, origin*4096) if swapped else (origin*4096, new*4096)
    old = record(41+origin, VALID)
    candidate_seq = 42+origin
    cases = []

    def start(state=NEW):
        data = bytearray(b"\xff"*8192)
        data[old_offset:old_offset+32] = old
        data[new_offset:new_offset+32] = record(candidate_seq, state)
        return data

    def step(data, mask=3, fault=0, preserve=True):
        result = boot((ctypes.c_ubyte*8192).from_buffer(data), mask, fault, slot_size)
        if preserve:
            require(data[old_offset:old_offset+32] == old, "original selector changed")
        return result

    def expect(name, actual, expected):
        require(actual == expected, f"{name}: got {actual}, expected {expected}")
        cases.append(name)
        print(f"PASS size={slot_size:x} rollback={int(rollback)} app{origin} sector={old_offset//4096} {name} -> {actual}")

    def state_of(data):
        return struct.unpack_from("<I", data, new_offset+24)[0]

    # First installation before switching otadata. Treat mid-erase and
    # mid-write as a non-loadable image, then test the fully written image.
    for mask, label in ((1 << origin, "incomplete"), (3, "complete")):
        data = start()
        data[new_offset:new_offset+32] = b"\xff"*32
        expect(f"before-selection-{label}", step(data, mask), origin)
    for state, name in [(NEW, "new"), (VALID, "premature-valid"), (UNDEFINED, "undefined"),
                        (PENDING, "already-pending"), (ABORTED, "aborted"), (INVALID, "invalid")]:
        data = start(state)
        first = step(data)
        after = state_of(data)
        second = step(data)  # crash before any application code
        rejected = state in (ABORTED, INVALID) or (state == PENDING and rollback)
        trial = rollback and state == NEW
        want = origin if rejected else new
        expected_state = ABORTED if rollback and state == PENDING else PENDING if trial else state
        expect(name, (first, after, second), (want, expected_state, origin if trial else want))

    # Transfer the state selected by IDF to the real ProBoot policy. Model
    # successful IDF confirmation/rejection writes and then boot a second time.
    for event, name in enumerate(("healthy", "bad-sd", "no-render", "down", "confirm-error", "timeout")):
        data = start()
        first = step(data)
        action = app(first, state_of(data), True, event, data)
        if action in (1, 3):
            data[new_offset:new_offset+32] = record(candidate_seq, VALID if action == 1 else INVALID)
        expected = (1 if event == 0 else 4 if event == 5 else 3) if rollback else (2 if event in (1, 2, 3) else 5)
        expect(name, (first, action, step(data)), (new, expected, origin if rollback and event else new))
    for state in (VALID, NEW, UNDEFINED, INVALID, ABORTED):
        expect(f"unverified-{state}", app(new, state, True, 0), 5)
        expect(f"unverified-key-{state}", app(new, state, True, 3), 2)
    for state in (VALID, NEW, UNDEFINED):
        # A long physical press followed by release may reject only the
        # current app. Do not recast the previous VALID app as a fresh trial.
        for event in (*range(23, 34), 36):
            action = app(new, state, True, event)
            expect(f"manual-return-{state}-{event}", action, 3 if event == 23 else 2)
            if action == 3:
                data = start(INVALID)
                expect("manual-return-next-boot", (step(data), step(data)), (origin, origin))
        expect("no-return-without-backup", app(new, state, False, 23), 2)
    for label, pos in (("bad-backup-crc", old_offset+28), ("bad-active-crc", new_offset+28)):
        data = start()
        require(step(data) == new, "setup")
        data[pos] ^= 1
        snapshot = bytes(data)
        expect(label, app(new, state_of(data), True, 0, data), 5)
        require(data == snapshot, "unexpected write after selector corruption")
    if rollback:
        for event, label in enumerate(("running-image", "selector-read", "duplicate", "selector-crc", "late-crc",
                                       "future", "receipt-write", "no-nvs", "changed-sequence", "other-build",
                                       "other-slot", "receipt-read", "truncated-receipt", "later-crc", "later-duplicate",
                                       "later-future", "later-read"), 6):
            expected = 3 if event == 6 else 2 if event == 10 else 5 if event < 12 else 1
            expect(label, app(new, PENDING, True, event), expected)
        expect("no-write-after-other-board", app(new, PENDING, True, 34), 1)
        expect("no-write-after-table-change", app(new, PENDING, True, 35), 1)
        expect("no-write-after-lone-confirmation", app(new, PENDING, False, 0), 1)
    data = start()
    require(step(data, 1 << new) == new, "setup")
    expect("no-explicit-rejection-without-backup", app(new, state_of(data), False, 1), 2)
    expect("bad-image", step(start(), 1 << origin), origin)
    expect("neither-loadable", step(start(), 0), -1)
    expect("unreadable-otadata", step(start(), fault=1), -2)
    for size in range(32):
        data = start()
        data[new_offset+size:new_offset+32] = b"\xff"*(32-size)
        expect(f"interrupted-selector-{size}", step(data), origin)
    data = start()
    data[new_offset+28] ^= 1
    expect("bad-crc", step(data), origin)
    data = start()
    data[new_offset+24] ^= 2  # seq CRC does not protect the state
    expect("state-changed-to-valid", (step(data), step(data)), (new, new))
    data = start()
    expect("missing-backup", (step(data, 1 << new), step(data, 1 << new)), (new, new))
    data = bytearray(b"\xff"*8192)
    expect("erased-selectors", step(data, preserve=False), 0)
    data = start()
    data[old_offset:old_offset+32] = b"\xff"*32
    expect("lost-old-selector", (step(data, preserve=False), step(data, preserve=False)),
           (new, 0 if rollback else new))
    if rollback:
        for size in range(32):
            data = start()
            require(step(data) == new and state_of(data) == PENDING, "expected trial")
            valid = record(candidate_seq, VALID)
            data[new_offset:new_offset+32] = valid[:size] + b"\xff"*(32-size)
            expect(f"interrupted-confirmation-{size}", step(data), origin)
        data = start()
        expect("erase-failed", (step(data, fault=2), state_of(data), step(data)), (new, NEW, new))
        for fault in (3, 4):
            for phase in ("pending", "abort"):
                data = start()
                if phase == "abort":
                    require(step(data) == new, "setup")
                expect(f"cut-{phase}-{fault}", (step(data, fault=fault), step(data)), (-3, origin))
        data = start()
        require(step(data) == new, "setup")
        data[new_offset:new_offset+32] = record(candidate_seq, INVALID)
        expect("explicit-rejection", step(data), origin)
    return len(cases)


def read(path, limit):
    require(path.is_file() and path.stat().st_size <= limit, "expected bounded regular file")
    return path.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("candidate", "reference", "table", "idf"):
        parser.add_argument("--"+name, type=Path, required=True)
    for name in ("candidate-sha", "reference-sha"):
        parser.add_argument("--"+name, required=True)
    args = parser.parse_args()
    limit = check_table(read(args.table, 4096), installed=True)
    candidate, reference = read(args.candidate, SLOT), read(args.reference, SLOT)
    require(max(len(candidate), len(reference)) <= min(limit, 0x640000), "image too large for both layouts")
    check_pair(candidate, reference, args.candidate_sha, args.reference_sha)
    print("PASS local build inputs only. Reference is a fixture, not a proven backup.")
    print("Candidate", digest(candidate), "reference", digest(reference))
    require(zlib.crc32(struct.pack("<I", 1), UNDEFINED) == 0x4743989a, "CRC convention")
    with tempfile.TemporaryDirectory() as work:
        tmp = Path(work)
        app = compile_app(tmp)
        count = sum(simulate(r, boot, i, app, swap, size) for r, boot in compile_profiles(args.idf, tmp)
                    for size in (0x640000, SLOT) for i in (0, 1) for swap in (False, True))
    print("Expected outcomes matched:", count)
    print("LOCKED DEVICE: UNVERIFIED. No installation authorized or performed.")


if __name__ == "__main__":
    main()
