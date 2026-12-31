"""Boot failure injection for the local X4 Pro SDL profile. No device I/O."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def main(program):
    root = Path(tempfile.mkdtemp(prefix="pro-recovery-"))
    print(root, flush=True)

    def boot(name, trial=False, fault="", prior=0, card=False, used=False, rollback=False, safe=False, first=False):
        sd = root / name
        sd.mkdir()
        image = sd / "CPR-X4PRO-RECOVERY.bin"
        marker = image.with_suffix(".used")
        if card:
            image.write_bytes(b"corrupt")
        if used:
            marker.write_bytes(b"keep")
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
                   CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_INPUT_SCRIPT=("500:HOME:70;1200:SWIPE:240,4,240,290,300;2200:QUIT"
                                                if safe else "1300:QUIT"),
                   CPR_SIM_FAULT=fault, CPR_SIM_FAILED_BOOTS=str(prior))
        env.pop("CPR_SIM_TRIAL", None)
        env.pop("CPR_SIM_FIRST_INSTALL", None)
        if first:
            env["CPR_SIM_FIRST_INSTALL"] = "1"
        if trial:
            env["CPR_SIM_TRIAL"] = "1"
        result = subprocess.run([program], env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=16)
        log = result.stdout.decode(errors="replace")
        (sd / "boot.log").write_text(log)
        assert result.returncode == (42 if rollback else 0), (name, log[-500:])
        assert ("SIM rollback requested" in log) == rollback, name
        assert ("Trial confirmed" in log) == (trial and not fault and not rollback), name
        if trial and not fault and not rollback:
            assert log.index("Entering activity: Home") < log.index("Trial confirmed"), name
        if safe:
            assert "Entering activity: FrontlightPanel" not in log, name
            assert "Safe mode, skipping normal boot" in log, (name, log[-600:])
            assert "Entering activity: SdFirmwareUpdate" in log and "Entering activity: Home" not in log, name
        if fault in ("no-backup", "rollback"):
            assert "Rollback unavailable" in log, name
        if first:
            assert "Unverified first boot, updates locked" in log
            assert "Trial confirmed" not in log and "Entering activity: SdFirmwareUpdate" not in log
            assert "SIM rollback requested" not in log and "Entering activity: FileBrowser" not in log
            if fault or prior == 3:
                assert "Boot rejected" in log and "Diagnostic passed" not in log
                if fault in ("root", "running-image", "touch", "down", "busy", "framebuffer") or prior == 3:
                    assert "Entering activity: Home" not in log and "SD font resolver ready" not in log
            else:
                assert log.index("Built-in display and SD diagnostic passed") < log.index("Entering activity: Home")
                assert log.index("Entering activity: Home") < log.index("Diagnostic passed, firmware writes remain locked")
        consumed = card and not used and not trial and not first and fault == "down"
        assert ("Headless recovery result" in log) == consumed, name
        if consumed:
            assert marker.read_bytes() == b"corrupt" and not image.exists(), name
        if used:
            assert marker.read_bytes() == b"keep", name
        if card and not consumed:
            assert image.read_bytes() == b"corrupt", name
        if not trial and not safe and not first:
            assert "Entering activity: Home" in log, name
        print("PASS", name, flush=True)

    boot("healthy-trial", True)
    for fault in ("timer", "sd", "root", "touch", "running-image", "framebuffer", "busy", "display", "render", "confirm", "down"):
        boot("reject-" + fault, True, fault, card=True, rollback=True)
    for fault in ("no-backup", "rollback"):
        boot(fault, True, fault)
    for fault in ("", "sd", "root", "touch", "running-image", "framebuffer", "busy", "display", "render", "down"):
        boot("first-" + (fault or "healthy"), fault=fault, first=True, card=True)
    boot("first-crash-loop", prior=3, first=True, card=True)
    boot("two-interruptions", prior=2)
    boot("three-interruptions", prior=3, safe=True)
    boot("interrupted-trial", True, prior=3, rollback=True)
    boot("file-alone", card=True)
    boot("key-alone", fault="down", safe=True)
    boot("short-hold", fault="release", card=True, safe=True)
    boot("one-shot", fault="down", card=True, safe=True)
    boot("stale-marker", fault="down", card=True, safe=True, used=True)


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
