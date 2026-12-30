"""Compare every generated glyph with the original using the firmware decoder."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
font = root / "lib/EpdFont"
source = font / "builtinFonts"
with tempfile.TemporaryDirectory() as work:
    target = Path(work)
    subprocess.run([sys.executable, str(font / "scripts/share_builtin_tables.py"), str(source), work], check=True)
    faces = re.findall(r'#include <builtinFonts/(\w+)\.h>', (source / "all.h").read_text())
    assert faces
    harness = target / "test.cpp"
    with harness.open("w") as out:
        out.write("""
#include <cstddef>
#include <cstdio>
#include <cassert>
#include "BuiltinFontsShared.generated.h"
namespace original {
""")
        for face in faces:
            out.write(f'#include <builtinFonts/{face}.h>\n')
        out.write("""
}
size_t total = 0;
template <size_t N>
void compare(const EpdFontData& packed, const EpdGlyph (&original)[N]) {
  for (size_t i = 0; i < N; ++i) {
    EpdGlyph decoded{};
    const auto& a = packed.glyphAt(i, decoded);
    const auto& b = original[i];
    assert(a.width == b.width && a.height == b.height && a.advanceX == b.advanceX);
    assert(a.left == b.left && a.top == b.top);
    assert(a.dataOffset == b.dataOffset && a.dataLength == b.dataLength);
    ++total;
  }
}
int main() {
""")
        for face in faces:
            text = (source / (face + ".h")).read_text()
            descriptor = re.search(r"EpdFontData (\w+) =", text)[1]
            glyphs = re.search(r"EpdGlyph (\w+)\[\]", text)[1]
            out.write(f"compare({descriptor}, original::{glyphs});\n")
        out.write('printf("%zu glyphs verified\\n", total);\n}\n')
    subprocess.run(["c++", "-std=c++20", "-DCROSSPOINT_PACKED_BUILTIN_FONTS", "-I", str(font),
                    str(harness), "-o", str(target / "test")], check=True)
    subprocess.run([str(target / "test")], check=True)
