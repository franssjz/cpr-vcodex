#include <Xtc/XtcParser.h>
#include <gtest/gtest.h>

namespace {
void checkPage(uint32_t container, uint32_t pageMagic, uint8_t expected) {
  xtc::XtcHeader header{};
  header.magic = container;
  header.versionMajor = 1;
  header.pageCount = 1;
  header.pageTableOffset = sizeof(header);
  header.dataOffset = sizeof(header) + sizeof(xtc::PageTableEntry);
  xtc::PageTableEntry entry{header.dataOffset, sizeof(pageMagic), 480, 800};
  std::vector<uint8_t> bytes(header.dataOffset + sizeof(pageMagic));
  memcpy(bytes.data(), &header, sizeof(header));
  memcpy(bytes.data() + header.pageTableOffset, &entry, sizeof(entry));
  memcpy(bytes.data() + header.dataOffset, &pageMagic, sizeof(pageMagic));
  Storage.setFile("test.xtc", std::move(bytes));
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("test.xtc"), xtc::XtcError::OK);
  EXPECT_EQ(parser.getBitDepth(), expected);
}
}  // namespace

TEST(XtcDepth, PageOverridesContainerInBothDirections) {
  checkPage(xtc::XTC_MAGIC, xtc::XTH_MAGIC, 2);
  checkPage(xtc::XTCH_MAGIC, xtc::XTG_MAGIC, 1);
}
TEST(XtcDepth, ConsistentAndUnknownMagicKeepContainerDepth) {
  checkPage(xtc::XTC_MAGIC, xtc::XTG_MAGIC, 1);
  checkPage(xtc::XTCH_MAGIC, xtc::XTH_MAGIC, 2);
  checkPage(xtc::XTCH_MAGIC, 0, 2);
}
