#include <Arduino.h>
#include <Epub/Page.h>
#include <GfxRenderer.h>
#include <MemoryManager.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "src/activities/settings/TextSettingsPreview.h"
#include "src/util/ParagraphIndentMigration.h"

#define class struct
#define private public
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#undef private
#undef class

namespace {

class ChapterHtmlSlimParserTest : public ::testing::TestWithParam<const char*> {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{"/tmp"};
  ChapterHtmlSlimParser parser{nullptr,
                               filepath,
                               renderer,
                               0,
                               1.0f,
                               false,
                               false,  // forceParagraphIndents (fork)
                               0,
                               static_cast<uint16_t>(renderer.getScreenWidth()),
                               static_cast<uint16_t>(renderer.getScreenHeight()),
                               false,
                               false,
                               {},
                               true,
                               "",
                               "",
                               0,
                               {},
                               nullptr,
                               &cssParser};

  std::vector<std::filesystem::path> fixturePaths;

  std::string writeFixture(const char* name, const std::string& contents) {
    const auto path = std::filesystem::temp_directory_path() / name;
    fixturePaths.push_back(path);
    HalFile output;
    EXPECT_TRUE(output.open(path.string().c_str(), "wb"));
    EXPECT_EQ(output.write(contents.data(), contents.size()), contents.size());
    return path.string();
  }

  void SetUp() override { parser.currentTextBlock = std::make_unique<ParsedText>(false); }
  void TearDown() override {
    parser.abortParse();
    ESP = EspHostStub{};
    auto& memoryManager = freeink::MemoryManager::instance();
    memoryManager.onClearCaches = {};
    memoryManager.clearCachesCalls = 0;
    for (const auto& path : fixturePaths) std::filesystem::remove(path);
  }
};

TEST_F(ChapterHtmlSlimParserTest, HealthyLayoutDoesNotEvictCaches) {
  EXPECT_FALSE(parser.shouldAbortForLowMemory("test"));
  EXPECT_EQ(freeink::MemoryManager::instance().clearCachesCalls, 0u);
}

TEST_F(ChapterHtmlSlimParserTest, FragmentedLayoutReclaimsCachesBeforeRejectingTheChapter) {
  ESP.freeHeap = 96 * 1024;
  ESP.maxAllocHeap = 12 * 1024;
  auto& memoryManager = freeink::MemoryManager::instance();
  memoryManager.onClearCaches = [](size_t) {
    ESP.freeHeap += 8 * 1024;
    ESP.maxAllocHeap = 40 * 1024;
    return 8 * 1024;
  };

  EXPECT_FALSE(parser.shouldAbortForLowMemory("test"));
  EXPECT_EQ(memoryManager.clearCachesCalls, 1u);
  EXPECT_FALSE(parser.lowMemoryAbort);
}

TEST_F(ChapterHtmlSlimParserTest, UnrecoverableLayoutPressureStillAbortsAndDoesNotRepeatEviction) {
  ESP.freeHeap = 24 * 1024;
  ESP.maxAllocHeap = 12 * 1024;
  EXPECT_TRUE(parser.shouldAbortForLowMemory("test"));
  EXPECT_TRUE(parser.lowMemoryAbort);
  EXPECT_TRUE(parser.shouldAbortForLowMemory("test again"));
  EXPECT_EQ(freeink::MemoryManager::instance().clearCachesCalls, 1u);
}

TEST_F(ChapterHtmlSlimParserTest, IncrementalLayoutReclaimsRepopulatedCachesWithoutDroppingTextOrCss) {
  parser.paragraphAlignment = static_cast<uint8_t>(CssTextAlign::None);
  const auto cssPath = writeFixture("crosspoint-layout-reclaim.css", "p { text-align: center; }");
  HalFile cssFile;
  ASSERT_TRUE(cssFile.open(cssPath.c_str(), "rb"));
  ASSERT_EQ(cssParser.loadFromStream(cssFile), CssParser::ParseResult::Complete);
  cssFile.close();
  ASSERT_FALSE(cssParser.empty());

  std::string html = "<html><body>";
  std::vector<std::string> expected;
  for (int i = 0; i < 200; ++i) {
    expected.push_back("word" + std::to_string(i));
    html += "<p>" + expected.back() + "</p>";
  }
  html += "</body></html>";
  filepath = writeFixture("crosspoint-layout-reclaim.xhtml", html);
  std::vector<std::string> actual;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto) {
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      EXPECT_EQ(block.getBlockStyle().alignment, CssTextAlign::Center);
      for (uint16_t i = 0; i < block.wordCount(); ++i) actual.emplace_back(block.wordText(i));
    }
  };

  ASSERT_TRUE(parser.beginParse());
  auto& memoryManager = freeink::MemoryManager::instance();
  memoryManager.onClearCaches = [](size_t) {
    ESP.freeHeap = 80 * 1024;
    ESP.maxAllocHeap = 64 * 1024;
    return 56 * 1024;
  };
  unsigned steps = 0;
  for (;;) {
    // Simulate rendering having refilled glyph caches between parser buffers.
    ESP.freeHeap = 24 * 1024;
    ESP.maxAllocHeap = 12 * 1024;
    const auto status = parser.parseStep();
    ++steps;
    ASSERT_NE(status, ChapterHtmlSlimParser::ParseStatus::Error);
    ASSERT_FALSE(cssParser.empty());
    if (status == ChapterHtmlSlimParser::ParseStatus::Done) break;
    ASSERT_LT(steps, 20u);
  }
  EXPECT_GT(steps, 1u);
  EXPECT_EQ(memoryManager.clearCachesCalls, steps);
  ASSERT_TRUE(parser.finishParse());
  EXPECT_EQ(actual, expected);
}

TEST_F(ChapterHtmlSlimParserTest, RubySurvivesPartialParagraphExtraction) {
  ParsedText text(false);
  text.addWord("a", EpdFontFamily::REGULAR);
  text.addWord("b", EpdFontFamily::REGULAR);
  text.addWord("c", EpdFontFamily::REGULAR);
  text.setRubyForWordAt(2, "c");
  size_t lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 20,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        EXPECT_FALSE(line->hasRuby());
      },
      false);
  EXPECT_EQ(lines, 1u);
  const size_t retainedWords = text.size();
  ASSERT_GT(retainedWords, 0u);
  ASSERT_LT(retainedWords, 3u);
  text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
    ++lines;
    ASSERT_EQ(line->wordCount(), retainedWords);
    EXPECT_STREQ(line->rubyText(retainedWords - 1), "c");
    for (size_t i = 0; i + 1 < retainedWords; ++i) EXPECT_STREQ(line->rubyText(i), "");
  });
  EXPECT_EQ(lines, 2u);
}

TEST_F(ChapterHtmlSlimParserTest, UnequalTableCellsAndRubySurvivePageBreaks) {
  parser.viewportWidth = 240;
  parser.viewportHeight = 32;
  ChapterHtmlSlimParser::BufferedTable table;
  table.maxCols = 2;
  table.totalCells = 2;
  table.rows.emplace_back();
  auto& row = table.rows.back();
  row.effectiveColumnCount = 2;
  row.hasDataCell = true;
  std::multiset<std::string> expected;
  for (int column = 0; column < 2; ++column) {
    auto cell = std::make_unique<ParsedText>(false);
    for (int index = 0; index < (column == 0 ? 30 : 3); ++index) {
      const auto word = std::string(column == 0 ? "left" : "right") + std::to_string(index);
      expected.insert(word);
      cell->addWord(word, EpdFontFamily::REGULAR);
    }
    if (column == 0) cell->setRubyGroupAt(0, 2, "reading");
    row.cells.emplace_back();
    row.cells.back().text = std::move(cell);
  }
  std::multiset<std::string> actual;
  unsigned pages = 0;
  unsigned rubyLines = 0;
  auto inspect = [&](std::unique_ptr<Page> page, auto) {
    ++pages;
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = *line.getBlock();
      ASSERT_TRUE(block.valid());
      EXPECT_LE(element->yPos + 16 + block.getRubyShift(12), parser.viewportHeight);
      rubyLines += block.hasRuby();
      for (uint16_t word = 0; word < block.wordCount(); ++word) actual.insert(block.wordText(word));
    }
  };
  parser.completePageFn = inspect;
  parser.emitBufferedTableAsParagraphs(table);
  ASSERT_NE(parser.currentPage, nullptr);
  inspect(std::move(parser.currentPage), ChapterHtmlSlimParser::ParagraphLutEntry{});
  EXPECT_GT(pages, 2u);
  EXPECT_EQ(rubyLines, 1u);
  EXPECT_EQ(actual, expected);
}

TEST_F(ChapterHtmlSlimParserTest, PageImageDeserializeRejectsMissingImageBlock) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-missing-image-cache.bin";
  {
    HalFile output;
    ASSERT_TRUE(output.open(path.string().c_str(), "wb"));
    const int16_t coordinates[] = {0, 0};
    output.write(coordinates, sizeof(coordinates));
  }
  HalFile input;
  ASSERT_TRUE(input.open(path.string().c_str(), "rb"));
  EXPECT_EQ(PageImage::deserialize(input), nullptr);
}

TEST_P(ChapterHtmlSlimParserTest, KeepsCssVerticalAlignAndInternalLinkMetadata) {
  const char* verticalAlign = GetParam();
  const char* expectedHref = "#note-target";
  const XML_Char* attributes[] = {"href", expectedHref, "style", verticalAlign, nullptr};

  ChapterHtmlSlimParser::startElement(&parser, "a", attributes);
  const uint8_t linkId = parser.currentFootnoteLinkId;
  ASSERT_NE(linkId, 0u);
  ChapterHtmlSlimParser::characterData(&parser, "1", 1);
  ChapterHtmlSlimParser::endElement(&parser, "a");

  ASSERT_EQ(parser.currentTextBlock->size(), 1u);
  const auto style = parser.currentTextBlock->getWordStyleAt(0);
  const auto expectedStyle =
      std::string(verticalAlign).find("super") != std::string::npos ? EpdFontFamily::SUP : EpdFontFamily::SUB;
  EXPECT_NE(static_cast<uint8_t>(style) & static_cast<uint8_t>(expectedStyle), 0u);

  ASSERT_EQ(parser.pendingFootnotes.size(), 1u);
  const FootnoteEntry& footnote = parser.pendingFootnotes.front().second;
  EXPECT_STREQ(footnote.href, expectedHref);
  ASSERT_EQ(parser.currentTextBlock->wordLinkIds.size(), 1u);
  EXPECT_EQ(parser.currentTextBlock->wordLinkIds.front(), linkId);
  EXPECT_TRUE(parser.currentTextBlock->linkTargetMatches(linkId, expectedHref));
}

INSTANTIATE_TEST_SUITE_P(CssVerticalAlign, ChapterHtmlSlimParserTest,
                         ::testing::Values("vertical-align: super", "vertical-align: sub"));

TEST_F(ChapterHtmlSlimParserTest, ParagraphWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, HeaderWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "h1", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, SpanWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "Before ", 7);
  ChapterHtmlSlimParser::startElement(&parser, "span", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::characterData(&parser, " After ", 7);

  ASSERT_EQ(parser.currentTextBlock->size(), 2);
  ASSERT_EQ(parser.currentTextBlock->wordAt(0), "Before");
  ASSERT_EQ(parser.currentTextBlock->wordAt(1), "After");
}

TEST_F(ChapterHtmlSlimParserTest, DivWithHiddenAttributeContentShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "div", attributes);
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, PassesIndentSettingsToNewTextBlock) {
  for (bool extraSpacing : {false, true}) {
    parser.extraParagraphSpacing = extraSpacing;
    parser.currentTextBlock.reset();
    parser.setParagraphIndentSpaces(5);
    parser.startNewTextBlock(BlockStyle());
    ASSERT_NE(parser.currentTextBlock, nullptr);
    EXPECT_EQ(parser.currentTextBlock->paragraphIndentSpaces, 5);
  }
}

}  // namespace

TEST(ParagraphIndentation, OverridesNonnegativeCssAndPreservesHangingIndent) {
  GfxRenderer renderer;
  for (int cssIndent : {-6, 0, 13}) {
    for (uint8_t spaces : {0, 1, 2, 5}) {
      BlockStyle style;
      style.alignment = CssTextAlign::Left;
      style.textIndentDefined = true;
      style.textIndent = cssIndent;
      ParsedText text(false, true, false, false, style, spaces);
      text.addWord("word", EpdFontFamily::REGULAR);
      bool sawLine = false;
      text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
        sawLine = true;
        EXPECT_EQ(line->wordXpos(0), cssIndent < 0 ? cssIndent : 4 * spaces);
      });
      EXPECT_TRUE(sawLine);
    }
  }
  for (uint8_t spaces : {0, 2}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    ParsedText text(false, true, false, false, style, spaces);
    text.addWord("word", EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(
        renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(line->wordXpos(0), 4 * spaces); });
  }
}

TEST(ParagraphIndentation, PreservesAlignmentEligibilityAndScaledSpaceRounding) {
  GfxRenderer renderer;
  for (const auto alignment : {CssTextAlign::Left, CssTextAlign::Center}) {
    for (uint8_t spaces : {0, 2}) {
      BlockStyle style;
      style.alignment = alignment;
      style.textIndentDefined = true;
      style.textIndent = 0;
      ParsedText text(false, true, false, false, style, spaces);
      text.addWord("word", EpdFontFamily::REGULAR);
      text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
        if (alignment == CssTextAlign::Left)
          EXPECT_EQ(line->wordXpos(0), 4 * spaces);
        else
          EXPECT_EQ(line->wordXpos(0), 84);
      });
    }
  }
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  ParsedText text(false, true, false, false, style, 2);
  text.addWord("word", EpdFontFamily::REGULAR);
  text.layoutAndExtractLines(
      renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(line->wordXpos(0), 6); }, true, 0, 75);
}

TEST(ParagraphIndentation, ReducesOnlyFirstLineAvailableWidth) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  for (uint8_t spaces : {1, 2, 5}) {
    ParsedText text(false, true, false, false, style, spaces);
    text.addWord("ab", EpdFontFamily::REGULAR);
    text.addWord("cd", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 40, [&](std::unique_ptr<TextBlock>, auto) { ++lines; });
    EXPECT_EQ(lines, spaces == 1 ? 1u : 2u);
  }
}

TEST(ParagraphIndentation, PreviewKeyTracksOffAndWidths) {
  textsettings::PreviewKey off;
  EXPECT_EQ(off.paragraphIndentSpaces, 2);
  off.paragraphIndentSpaces = 0;
  auto on = off;
  on.paragraphIndentSpaces = 5;
  EXPECT_NE(off, on);
  on.paragraphIndentSpaces = 2;
  EXPECT_NE(off, on);
}

TEST(ParagraphIndentation, MigratesLegacySettingsAndClampsWidths) {
  EXPECT_EQ(migrateParagraphIndentSpaces(false, 0, true), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(false, 0, false), 2);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 0, false), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 2, true), 2);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 5, false), 5);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, -1, false), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 300, false), 5);
}

TEST(TextSpacingLayout, TrackingSeparatesCjkTokensAndScalesWordSpaces) {
  GfxRenderer renderer;
  for (bool hyphenation : {false, true}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, true, hyphenation, false, style, 0);
    text.addWord("一二三", EpdFontFamily::REGULAR);
    text.addWord("四五", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(
        renderer, 0, 200,
        [&](std::unique_ptr<TextBlock> line, auto) {
          ++lines;
          ASSERT_EQ(line->wordCount(), 5);
          EXPECT_EQ(line->wordXpos(0), 0);
          EXPECT_EQ(line->wordXpos(1), 7);  // 8 px glyph, -1 px tracking
          EXPECT_EQ(line->wordXpos(2), 14);
          EXPECT_EQ(line->wordXpos(3), 28);  // 8 px glyph plus 150% of a 4 px space, no tracking
          EXPECT_EQ(line->wordXpos(4), 35);
        },
        true, -1, 150);
    EXPECT_EQ(lines, 1u);
  }
  EXPECT_EQ(renderer.getTextAdvanceX(0, "ab", EpdFontFamily::REGULAR), 16);
  EXPECT_EQ(renderer.getSpaceWidth(0, EpdFontFamily::REGULAR), 4);
}

TEST(TextSpacingLayout, WordSpacingChangesWrapThreshold) {
  GfxRenderer renderer;
  for (uint8_t percent : {50, 100, 125, 200}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, true, false, false, style, 0);
    text.addWord("ab", EpdFontFamily::REGULAR);
    text.addWord("cd", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 36, [&](std::unique_ptr<TextBlock>, auto) { ++lines; }, true, 0, percent);
    EXPECT_EQ(lines, percent > 100 ? 2u : 1u);  // 16 + 16 + scaled 4 px space
  }
}

TEST(TextSpacingLayout, InlineStyleContinuesTheSameWordForPace) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  style.textIndentDefined = true;
  ParsedText text(false, true, false, false, style, 0);
  text.addWord("read", EpdFontFamily::REGULAR);
  text.addWord("ing", EpdFontFamily::BOLD, false, true);
  text.addWord("speed", EpdFontFamily::REGULAR);
  unsigned lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 200,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        ASSERT_EQ(3, line->wordCount());
        EXPECT_FALSE(line->wordJoinsPrevious(0));
        EXPECT_TRUE(line->wordJoinsPrevious(1));
        EXPECT_FALSE(line->wordJoinsPrevious(2));
      },
      true, 0, 100);
  EXPECT_EQ(1u, lines);
}

TEST(TextSpacingLayout, CachedPageRestoresSpacing) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  style.textIndentDefined = true;
  ParsedText text(false, true, false, false, style);
  text.addWord("一二三", EpdFontFamily::REGULAR);
  text.addWord("四五", EpdFontFamily::REGULAR);
  const auto path = (std::filesystem::temp_directory_path() / "crosspoint-text-spacing.bin").string();
  unsigned lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 200,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        Page page;
        page.elements.push_back(std::make_unique<PageLine>(std::move(line), 4, 12));
        const auto* original = static_cast<const PageLine&>(*page.elements[0]).getBlock();
        {
          HalFile file;
          ASSERT_TRUE(file.open(path.c_str(), "wb"));
          ASSERT_TRUE(page.serialize(file));
        }
        HalFile file;
        ASSERT_TRUE(file.open(path.c_str(), "rb"));
        auto cachedPage = Page::deserialize(file);
        ASSERT_NE(cachedPage, nullptr);
        ASSERT_EQ(cachedPage->elements.size(), 1);
        const auto* cached = static_cast<const PageLine&>(*cachedPage->elements[0]).getBlock();
        ASSERT_NE(cached, nullptr);
        EXPECT_EQ(cached->getBlockStyle().characterSpacing, -2);
        ASSERT_EQ(cached->wordCount(), 5);
        EXPECT_EQ(cached->wordXpos(3) - cached->wordXpos(2), 10);  // 8 + half-width space
        EXPECT_EQ(file.position(), file.size());
        ASSERT_EQ(cached->wordCount(), original->wordCount());
        for (uint16_t i = 0; i < original->wordCount(); ++i) EXPECT_EQ(cached->wordXpos(i), original->wordXpos(i));
      },
      true, -2, 50);
  EXPECT_EQ(lines, 1u);
  std::filesystem::remove(path);
}

TEST_F(ChapterHtmlSlimParserTest, ParserAppliesTextSpacingToParagraphs) {
  parser.setTextSpacing(-1, 150);
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  const std::string text = "\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89 \xe5\x9b\x9b\xe4\xba\x94";  // 一二三 四五
  ChapterHtmlSlimParser::characterData(&parser, text.c_str(), static_cast<int>(text.size()));
  ChapterHtmlSlimParser::endElement(&parser, "p");
  parser.makePages();
  ASSERT_NE(parser.currentPage, nullptr);
  unsigned lines = 0;
  for (const auto& element : parser.currentPage->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    ++lines;
    ASSERT_EQ(block.wordCount(), 5);
    EXPECT_EQ(block.getBlockStyle().characterSpacing, -1);
    EXPECT_EQ(block.wordXpos(1) - block.wordXpos(0), 7);   // 8 px glyph, -1 px tracking
    EXPECT_EQ(block.wordXpos(3) - block.wordXpos(2), 14);  // glyph plus 150% of a 4 px space
  }
  EXPECT_EQ(lines, 1u);
}

TEST(KoreanLayout, HangulWordsStayWholeAndWrapAtSpaces) {
  GfxRenderer renderer;
  {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, true, false, false, style, 0);
    text.addWord("가나다", EpdFontFamily::REGULAR);
    text.addWord("라마", EpdFontFamily::REGULAR);
    text.addWord("3개를", EpdFontFamily::REGULAR);
    text.addWord("iPhone을", EpdFontFamily::REGULAR);
    std::vector<std::vector<std::string>> lines;
    text.layoutAndExtractLines(renderer, 0, 60, [&](std::unique_ptr<TextBlock> line, auto) {
      auto& words = lines.emplace_back();
      for (uint16_t i = 0; i < line->wordCount(); ++i) words.emplace_back(line->wordText(i));
    });
    // 가나다 라마 is 24 + 4 + 16 px; adding 3개를 would need 72 px, and no break exists inside it.
    const std::vector<std::vector<std::string>> expected{{"가나다", "라마"}, {"3개를"}, {"iPhone을"}};
    EXPECT_EQ(lines, expected);
  }
}

TEST(KoreanLayout, JustifiedHangulStretchesOnlyWordSpaces) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, true, false, false, style, 0);
  for (const char* word : {"가나", "다라", "마바", "사아"}) text.addWord(word, EpdFontFamily::REGULAR);
  unsigned lines = 0;
  text.layoutAndExtractLines(renderer, 0, 60, [&](std::unique_ptr<TextBlock> line, auto) {
    if (lines++ != 0) return;
    // 3 x 16 px words + 2 x 4 px spaces leave 4 px, split across the two spaces only.
    ASSERT_EQ(line->wordCount(), 3);
    EXPECT_EQ(line->wordXpos(0), 0);
    EXPECT_EQ(line->wordXpos(1), 22);
    EXPECT_EQ(line->wordXpos(2), 44);
  });
  EXPECT_EQ(lines, 2u);
}

TEST(KoreanLayout, HangulGluedAcrossInlineStyleIsUnbreakable) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, true, false, false, style);
  text.addWord("가나", EpdFontFamily::REGULAR);
  text.addWord("한국", EpdFontFamily::REGULAR);
  text.addWord("어", EpdFontFamily::BOLD, false, /*attachToPrevious=*/true);
  std::vector<std::vector<std::string>> lines;
  text.layoutAndExtractLines(renderer, 0, 40, [&](std::unique_ptr<TextBlock> line, auto) {
    auto& words = lines.emplace_back();
    for (uint16_t i = 0; i < line->wordCount(); ++i) words.emplace_back(line->wordText(i));
  });
  // 가나 한국 fits in 36 px, but 어 is glued to 한국, so the whole word moves down.
  const std::vector<std::vector<std::string>> expected{{"가나"}, {"한국", "어"}};
  EXPECT_EQ(lines, expected);
}

namespace {

std::vector<std::string> parseHtmlToPageWords(ChapterHtmlSlimParser& parser, std::string& filepath,
                                              const std::string& html, const uint16_t width, const uint16_t height) {
  filepath = (std::filesystem::current_path() /
              (std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + ".xhtml"))
                 .string();
  HalFile file;
  EXPECT_TRUE(file.open(filepath.c_str(), "wb"));
  EXPECT_EQ(file.write(html.data(), html.size()), html.size());
  file.close();

  parser.viewportWidth = width;
  parser.viewportHeight = height;
  std::vector<std::string> pageWords;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto) {
    auto& words = pageWords.emplace_back(" ");
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) words += std::string(block.wordText(i)) + " ";
    }
  };
  EXPECT_TRUE(parser.parseAndBuildPages());
  std::filesystem::remove(filepath);
  return pageWords;
}

std::optional<uint16_t> findRecordedAnchor(const ChapterHtmlSlimParser& parser, const std::string& id) {
  for (const auto& [key, page] : parser.getAnchors()) {
    if (key == id) return page;
  }
  return std::nullopt;
}

}  // namespace

TEST_F(ChapterHtmlSlimParserTest, InlineFootnoteAnchorsInMultiPageParagraphResolveToExactPage) {
  std::string body = "<p>Intro <a id=\"ref0\" href=\"#fn0\">[0]</a> ";
  for (int i = 0; i < 30; ++i) body += "word" + std::to_string(i) + " ";
  body += "<a id=\"ref1\" href=\"#fn1\">[1]</a> ";
  for (int i = 30; i < 60; ++i) body += "word" + std::to_string(i) + " ";
  body += "<a id=\"ref2\" href=\"#fn2\">[2]</a> tail.</p>";

  const auto pageWords = parseHtmlToPageWords(parser, filepath, "<html><body>" + body + "</body></html>", 160, 60);
  ASSERT_GE(pageWords.size(), 3u);
  for (int n = 0; n < 3; ++n) {
    const auto recorded = findRecordedAnchor(parser, "ref" + std::to_string(n));
    ASSERT_TRUE(recorded.has_value());
    ASSERT_LT(*recorded, pageWords.size());
    for (int k = 0; k < pageWords.size(); k++)
      if (pageWords[k].find(" [" + std::to_string(n) + "] ") != std::string::npos)
        EXPECT_EQ(*recorded, k) << "ref " << n;
  }
}

TEST_F(ChapterHtmlSlimParserTest, BlockAnchorPushedToNextPageAndCarriedHeadingResolveToActualPage) {
  const std::string html =
      "<html><body>"
      "<p>Alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu</p>"
      "<h2 id=\"carried-h2\">Heading</h2>"
      "<p id=\"pushed-p\">Body one two three four five six seven eight</p>"
      "<p id=\"forced-p\" style=\"page-break-before:always\">Forced page text</p>"
      "</body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 160, 72);
  ASSERT_GE(pageWords.size(), 3u);

  const auto h2Page = findRecordedAnchor(parser, "carried-h2");
  const auto pushedPage = findRecordedAnchor(parser, "pushed-p");
  const auto forcedPage = findRecordedAnchor(parser, "forced-p");
  ASSERT_TRUE(h2Page && pushedPage && forcedPage);
  ASSERT_LT(*h2Page, pageWords.size());
  ASSERT_LT(*pushedPage, pageWords.size());
  ASSERT_LT(*forcedPage, pageWords.size());
  EXPECT_GT(*h2Page, 0u);
  EXPECT_EQ(*pushedPage, *h2Page);
  EXPECT_GT(*forcedPage, *pushedPage);
  EXPECT_NE(pageWords[*h2Page].find(" Heading "), std::string::npos);
  EXPECT_NE(pageWords[*pushedPage].find(" Body "), std::string::npos);
  EXPECT_NE(pageWords[*forcedPage].find(" Forced "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, BareBodyTocAnchorDoesNotEmitTrailingBlankPage) {
  parser.tocAnchors = {"chapter"};
  const auto pageWords =
      parseHtmlToPageWords(parser, filepath, "<html><body id=\"chapter\">Chapter text</body></html>", 160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" Chapter "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "chapter"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, InlineTocAnchorWithSiblingIdStaysOnItsContentPage) {
  parser.tocAnchors = {"target"};
  const auto pageWords = parseHtmlToPageWords(
      parser, filepath, "<html><body><p><a id=\"target\">MARK</a> chapter <a id=\"note\">note</a></p></body></html>",
      160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" MARK "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "target"), std::optional<uint16_t>(0));
  EXPECT_EQ(findRecordedAnchor(parser, "note"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, TerminalEmptyInlineTocAnchorDoesNotEmitTrailingBlankPage) {
  parser.tocAnchors = {"target"};
  const auto pageWords =
      parseHtmlToPageWords(parser, filepath, "<html><body><p>Text</p><a id=\"target\"/></body></html>", 160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" Text "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "target"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, StackedTableFallbackRetainsPerClosedCellAnchors) {
  std::string cell0;
  for (int i = 0; i < 40; ++i) cell0 += "alpha" + std::to_string(i) + " ";
  const std::string html =
      "<html><body><table><tr><td>a</td><td>b</td><td>c</td></tr>"
      "<tr><td>" +
      cell0 + "</td><td>Before <a id=\"cell2-anchor\">TARGET</a> after</td></tr></table></body></html>";
  // Unplanned 2-cell row in a narrow viewport falls back to stacked layout after both cells close.
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 60, 60);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "cell2-anchor");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" TARGET "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, InlineAnchorWithLeadingSpaceAfterBufferedWordResolvesToLinkPage) {
  std::string html = "<html><body><p>";
  for (int i = 0; i < 40; ++i) {
    html += "word" + std::to_string(i) + "<a id=\"ref" + std::to_string(i) + "\" href=\"#fn" + std::to_string(i) +
            "\"> [N" + std::to_string(i) + "]</a> ";
  }
  html += "tail1 tail2 tail3 tail4 tail5 tail6 tail7 tail8.</p></body></html>";

  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 140, 60);
  ASSERT_GE(pageWords.size(), 4u);
  int crossPageSplits = 0;
  for (int i = 0; i < 40; ++i) {
    const auto recorded = findRecordedAnchor(parser, "ref" + std::to_string(i));
    ASSERT_TRUE(recorded.has_value());
    ASSERT_LT(*recorded, pageWords.size());
    EXPECT_NE(pageWords[*recorded].find(" [N" + std::to_string(i) + "] "), std::string::npos);
    if (*recorded > 0 && pageWords[*recorded - 1].find(" word" + std::to_string(i) + " ") != std::string::npos) {
      ++crossPageSplits;
    }
  }
  EXPECT_GT(crossPageSplits, 0);
}

TEST_F(ChapterHtmlSlimParserTest, OversizedSplitWordBeforeInlineAnchorResolvesToMarkerPage) {
  const std::string html =
      "<html><body><p>"
      "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA "
      "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB "
      "<a id=\"after-split\" href=\"#fn\">[MARK]</a> "
      "follow1 follow2 follow3 follow4 follow5 follow6</p></body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 64, 36);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "after-split");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" [MARK] "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, AnchorOnDropCapParagraphResolvesToDropCapPage) {
  parser.embeddedStyle = true;
  const std::string html =
      "<html><body>"
      "<p>Before one two three four five six seven eight nine ten eleven twelve</p>"
      "<p id=\"dropcap-anchor\"><span style=\"float:left;font-size:3em\">T</span>he "
      "drop cap paragraph wraps beside the large initial letter on the next page.</p>"
      "</body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 140, 60);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "dropcap-anchor");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  // This renderer may keep the initial attached to the rest of the word.
  const auto& text = pageWords[*recorded];
  EXPECT_TRUE(text.find(" The ") != std::string::npos || text.find(" T he ") != std::string::npos ||
              text.find(" he ") != std::string::npos)
      << text;
}

TEST_F(ChapterHtmlSlimParserTest, CheckSoftHyphens) {
  parser.hyphenationEnabled = true;
  constexpr int count = 23;
  {
    std::string html = "<html><body><p>";
    for (int i = 0; i < count; ++i) html += "abcdef\xC2\xADghilmn ";
    html += "word<a href=\"#note\">1</a> ";
    for (int i = 0; i < 30; ++i) html += "tail ";
    html += "</p></body></html>";
    filepath = writeFixture("upstream-cpr-note.xhtml", html);
    parser.currentTextBlock.reset();
    parser.viewportHeight = 80;
    parser.viewportWidth = 175;
    int link = -1, note = -1, idx = 0;
    parser.completePageFn = [&](std::unique_ptr<Page> page, auto) {
      if (!page->links.empty()) link = idx;
      if (!page->footnotes.empty()) note = idx;
      idx++;
    };
    ASSERT_TRUE(parser.parseAndBuildPages());
    ASSERT_GE(link, 0);
    ASSERT_EQ(link, note) << "count " << count;
  }
}

TEST_F(ChapterHtmlSlimParserTest, CssRemainsAvailable) {
  const auto path = writeFixture("cpr-audit-css.css", "p {text-align: center;}");
  HalFile f;
  ASSERT_TRUE(f.open(path.c_str(), "rb"));
  ASSERT_EQ(cssParser.loadFromStream(f), CssParser::ParseResult::Complete);
  f.close();
  ASSERT_EQ(cssParser.resolveStyle("p", "").textAlign, CssTextAlign::Center);
  ESP.freeHeap = 46 * 1024;
  ESP.maxAllocHeap = 33 * 1024;
  ASSERT_FALSE(parser.shouldAbortForLowMemory("test"));
  EXPECT_EQ(cssParser.resolveStyle("p", "").textAlign, CssTextAlign::Center);
  ESP.freeHeap = 96 * 1024;
  ESP.maxAllocHeap = 22 * 1024;
  ASSERT_FALSE(parser.shouldAbortForLowMemory("test"));
  EXPECT_EQ(cssParser.resolveStyle("p", "").textAlign, CssTextAlign::Center);
}

TEST_F(ChapterHtmlSlimParserTest, NamedNote) {
  const auto words = parseHtmlToPageWords(
      parser, filepath, "<html><body><p><a href=\"#fn\">1</a></p><p><a name=\"fn\">Destination</a></p></body></html>",
      160, 80);
  ASSERT_EQ(words.size(), 1u);
  EXPECT_EQ(findRecordedAnchor(parser, "fn"), std::optional<uint16_t>(0));
}
TEST_F(ChapterHtmlSlimParserTest, NamedNoteControl) {
  const auto words = parseHtmlToPageWords(
      parser, filepath, "<html><body><p><a href=\"#fn\">1</a></p><p><a id=\"fn\">Destination</a></p></body></html>",
      160, 80);
  ASSERT_EQ(words.size(), 1u);
  EXPECT_EQ(findRecordedAnchor(parser, "fn"), std::optional<uint16_t>(0));
}
TEST_F(ChapterHtmlSlimParserTest, OrdinaryChapterLinkIsNotANote) {
  filepath = writeFixture("upstream-cpr-chapter.xhtml",
                          "<html><body><p><a href=\"chapter2.xhtml\">Chapter 2</a></p></body></html>");
  size_t notes = 0, links = 0;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto) {
    notes += page->footnotes.size();
    links += page->links.size();
  };
  ASSERT_TRUE(parser.parseAndBuildPages());
  ASSERT_GT(links, 0u);
  EXPECT_EQ(notes, 0u);
}
