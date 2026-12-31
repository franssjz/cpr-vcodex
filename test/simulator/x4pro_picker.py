"""Exercise the recovery browser on a crowded SD with unusable app data."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def main(program):
    with tempfile.TemporaryDirectory(prefix="pro-picker-") as tmp:
        sd = Path(tmp)
        for i in range(1200):
            (sd / f"book{i}.epub").touch()
        for i in range(70):
            (sd / f"firmware{i}.bin").touch()
        settings = sd / ".crosspoint"
        settings.write_bytes(b"broken")
        original = set(sd.iterdir())
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
                   CROSSPOINT_SIM_SD=tmp, CPR_SIM_FAILED_BOOTS="3", CPR_SIM_FAULT="",
                   CROSSPOINT_SIM_INPUT_SCRIPT="600:UP:70;1200:CONFIRM:70;1800:UP:70;2400:CONFIRM:70;"
                                               "3000:CONFIRM:70;3600:CONFIRM:70;4200:HOME:70;4900:QUIT")
        env.pop("CPR_SIM_TRIAL", None)
        result = subprocess.run([program], env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=16)
        log = result.stdout.decode(errors="replace")
        print(log)
        assert result.returncode == 0
        windows = re.findall(r"Recovery window offset=(\d+) entries=(\d+) more=(\d+)", log)
        first, second, third = ("0", "32", "1"), ("32", "32", "1"), ("64", "6", "0")
        assert windows == [first, second, third, second, first], windows
        assert "SD font resolver ready" not in log and "Entering activity: Home" not in log
        assert settings.read_bytes() == b"broken" and original == set(sd.iterdir())
        print("PASS recovery navigation with 70 images, 1200 books and unusable settings")


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
