import pathlib
import re
import unittest


HTML_PATH = pathlib.Path(__file__).resolve().parents[2] / "src" / "network" / "html" / "FilesPage.html"


class EpubOptimizerFallbackTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = (HTML_PATH.parent / "js" / "epub-optimizer.js").read_text(encoding="utf-8")

    def test_load_scripts_only_when_requested(self):
        page = HTML_PATH.read_text(encoding="utf-8")
        self.assertNotIn('<script src="/js/jszip.min.js"', page)
        self.assertNotIn("async function convertEpubFile(", page)
        self.assertIn("await ensureJSZip();", page)
        self.assertIn("await loadEpubScript('/js/epub-optimizer.js')", page)
        self.assertIn("epubScripts.delete(src)", page)
        self.assertIn("async function convertEpubFile(", self.source)
        picker = page.split("async function showImagePicker(file)", 1)[1].split("function renderImageGrid", 1)[0]
        self.assertIn("await ensureEpubOptimizer()", picker)
        self.assertNotIn("startConversionWithImageStates();", picker)
        self.assertNotIn("uploadFile();", picker)

    def test_failed_conversion_preserves_original_path(self):
        helper = re.search(
            r"function getConvertedImageOutputPath\(path, processingError\)\s*\{(?P<body>.*?)\n\}",
            self.source,
            re.DOTALL,
        )
        self.assertIsNotNone(helper)
        body = helper.group("body")
        self.assertIn("processingError ? path", body)
        self.assertIn("path.replace", body)

    def test_references_are_renamed_only_after_success(self):
        self.assertNotRegex(self.source, r"zip\.forEach\(p\s*=>[\s\S]*?renamed\[p\]")
        self.assertIn("if (!meta.processingError && newPath !== path) renamed[path] = newPath;", self.source)
        self.assertIn("getConvertedImageOutputPath(path, meta.processingError === true)", self.source)


if __name__ == "__main__":
    unittest.main()
