"""Check same-path EPUB replacement even when size and timestamp match."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

from stable_pages_power_stats import make_book


def boot(program, root, folder, source, label):
    sd = root / folder
    store = sd / ".crosspoint"
    store.mkdir(exist_ok=True, parents=True)
    (sd / "test.epub").write_bytes(source.read_bytes())
    os.utime(sd / "test.epub", (1700000000, 1700000000))
    state = dict(openEpubPath="/test.epub", lastSleepFromReader=True,
                 readerActivityLoadCount=0, showBootScreen=False)
    settings = dict(language="EN", showStatsAfterReading=0, readingStatsAutoBackup=0)
    (store / "state.json").write_text(json.dumps(state))
    (store / "settings.json").write_text(json.dumps(settings))
    frame = root / f"{label}.bmp"
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
               CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_INPUT_SCRIPT="6000:QUIT",
               CROSSPOINT_SIM_SCREENSHOTS=f"5000:{frame}")
    with (root / f"{label}.log").open("wb") as out:
        subprocess.run([str(program)], env=env, stdout=out, stderr=subprocess.STDOUT, timeout=40, check=True)
    assert any(store.rglob("book.bin"))
    return frame.read_bytes()


def main():
    program = Path(sys.argv[1]).resolve()
    root = Path(tempfile.mkdtemp(prefix="epub-replacement-"))
    print(root, flush=True)
    a, b = root / "a.epub", root / "b.epub"
    make_book(a, "missing")
    with zipfile.ZipFile(a) as old, zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED) as new:
        for name in old.namelist():
            body = old.read(name).replace(b"Stable page numbers", b"Second edition")
            body = body.replace(b"Stable pages use the same reference units at every font size.",
                                b"Different new edition contains different things, different pages, more text, more content.")
            new.writestr(name, body.replace(b"issue-207-regression", b"new-issue-207"))
    shorter = min((a, b), key=lambda path: path.stat().st_size)
    delta = abs(a.stat().st_size - b.stat().st_size)
    with zipfile.ZipFile(shorter, "a") as book:
        book.comment = b"x" * delta
    assert a.stat().st_size == b.stat().st_size
    first = boot(program, root, "reuse", a, "first")
    replacement = boot(program, root, "reuse", b, "replacement")
    clean = boot(program, root, "clean", b, "control")
    assert first != replacement, "old content still displayed"
    assert replacement == clean, "replacement does not match a clean boot"
    print("PASS replaced EPUB matches the new book on an empty card")


if __name__ == "__main__":
    main()
