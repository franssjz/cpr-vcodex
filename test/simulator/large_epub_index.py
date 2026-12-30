"""Build a real deflated multi-batch EPUB, check exact byte totals, then reopen."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile


def chapter(i):
    return f"Text/ch-{i:04d}.xhtml"


def make_large_book(path, count):
    totals = []
    total = 0
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as book:
        book.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        book.writestr("META-INF/container.xml",
                      '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">'
                      '<rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/>'
                      '</rootfiles></container>')
        manifest = "".join(f'<item id="c{i}" href="{chapter(i)}" media-type="application/xhtml+xml"/>'
                           for i in range(count))
        spine = "".join(f'<itemref idref="c{i}"/>' for i in range(count))
        book.writestr("book.opf", '<package xmlns="http://www.idpf.org/2007/opf" version="2.0">'
                      '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
                      '<dc:identifier>large-book</dc:identifier><dc:title>Large book</dc:title>'
                      '<dc:language>en</dc:language></metadata>'
                      f'<manifest>{manifest}</manifest><spine>{spine}</spine></package>')
        entries = []
        for i in range(count):
            body = ("Sample text. " * (1 + i % 23)) + str(i)
            data = f'<html xmlns="http://www.w3.org/1999/xhtml"><body><p>{body}</p></body></html>'.encode()
            total += len(data)
            totals.append(total)
            entries.append((chapter(i), data))
        # Directory order must not affect chapter indexing.
        for name, data in reversed(entries):
            book.writestr(name, data)
    return totals


def check_cache(cache, totals):
    data = cache.read_bytes()
    offset, count = struct.unpack_from("<IH", data, 1)
    assert count == len(totals), count
    for i, total in enumerate(totals):
        pos, = struct.unpack_from("<I", data, offset + 4 * i)
        length, = struct.unpack_from("<I", data, pos)
        pos += 4
        assert data[pos:pos + length].decode() == chapter(i), i
        actual, = struct.unpack_from("<I", data, pos + length)
        assert actual == total, (i, total, actual)


def main(program):
    sd = Path(tempfile.mkdtemp(prefix="large-epub-"))
    print(sd, flush=True)
    store = sd / ".crosspoint"
    store.mkdir()
    totals = make_large_book(sd / "large.epub", 1025)
    (store / "settings.json").write_text(json.dumps({
        "language": "EN", "readingStatsAutoBackup": 0, "showStatsAfterReading": 0,
    }))
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", CROSSPOINT_SIM_SD=str(sd),
               CROSSPOINT_SIM_INPUT_SCRIPT="13000:QUIT")
    for run in ("cold", "cached"):
        (store / "state.json").write_text(json.dumps({
            "openEpubPath": "/large.epub", "lastSleepFromReader": True,
            "readerActivityLoadCount": 0, "showBootScreen": False,
        }))
        with (sd / (run + ".log")).open("w") as stream:
            subprocess.run([program], env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=60, check=True)
        cache, = list(store.rglob("book.bin"))
        check_cache(cache, totals)
        if run == "cold":
            stamp = cache.stat().st_mtime_ns
        else:
            assert cache.stat().st_mtime_ns == stamp, "cached reopen rebuilt the book"
        print(f"PASS {run} 1025 spine entries and cumulative byte totals", flush=True)


if __name__ == "__main__":
    main(sys.argv[1])
