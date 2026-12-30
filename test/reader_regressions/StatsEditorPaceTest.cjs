// Exercise the offline editor's own normalizers without a browser or sample user data.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const html = fs.readFileSync(path.join(__dirname, "../../docs/reading-stats-editor/index.html"), "utf8");
const editor = vm.createContext({});
for (const name of ["toUInt", "clampPercent", "normalizeDay", "normalizeBook",
                    "normalizeDoc", "rebuildAggregatedDays", "readingSpeed"]) {
  const start = html.indexOf("    function " + name + "(");
  const end = html.indexOf("\n    }", start);
  assert.ok(start >= 0 && end > start, name);
  vm.runInContext(html.slice(start, end + 6), editor);
}

const days = [{dayOrdinal: 20000, readingMs: 38000}];
const doc = editor.normalizeDoc({
  formatVersion: 5, readingDays: days, books: [{path: "/test.epub", readingDays: days}]
});
const book = doc.books[0];
assert.equal(editor.readingSpeed(book), "--");
assert.equal(doc.readingDays[0].readingMs, 38000);
assert.equal(doc.legacyReadingDays.length, 0);

Object.assign(book, {paceWords: 301, paceSeconds: 33, pacePages: 3});
editor.rebuildAggregatedDays(doc);
const restored = editor.normalizeDoc(JSON.parse(JSON.stringify(doc)));
assert.equal(JSON.stringify(restored), JSON.stringify(doc));
assert.equal(editor.readingSpeed(restored.books[0]), 547);
for (const invalid of [{paceSeconds: 0}, {pacePages: 2}, {paceWords: 299},
                       {paceSeconds: 541}, {paceWords: 496}]) {
  assert.equal(editor.readingSpeed({...book, ...invalid}), "--");
}
