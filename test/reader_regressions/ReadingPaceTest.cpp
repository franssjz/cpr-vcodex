#include <gtest/gtest.h>

#include "src/activities/reader/BookReadingSpeed.h"

TEST(ReadingPace, RequiresThreePagesAndThreeHundredWords) {
  BookReadingSpeed pace;
  pace.record(120, 30);
  pace.record(120, 30);
  EXPECT_EQ(pace.wordsPerMinute(), 0u);
  pace.record(30, 10);
  EXPECT_EQ(pace.wordsPerMinute(), 0u);
  pace.record(30, 10);
  EXPECT_EQ(pace.wordsPerMinute(), 225u);
  EXPECT_EQ(pace.remainingMinutes(10), 4u);
}
TEST(ReadingPace, RejectsSkipsIdleAndCaptions) {
  BookReadingSpeed pace;
  pace.record(16, 3);
  pace.record(14, 14);
  pace.record(200, 8);
  pace.record(220, 181);
  EXPECT_EQ(pace.samples, 0u);
  EXPECT_EQ(pace.remainingMinutes(20), 0u);
}
TEST(ReadingPace, WeightedMergeAndOverflow) {
  BookReadingSpeed pace{300, 90, 3};
  pace.merge({300, 30, 3});
  EXPECT_EQ(pace.wordsPerMinute(), 300u);
  pace.merge({UINT32_MAX, 1, 1});
  EXPECT_EQ(pace.words, 600u);
  EXPECT_EQ(pace.samples, 6u);
}
TEST(ReadingPace, JoinsHyphenAndSuppressesUnsegmentedLanguages) {
  ReadingSpeedWordCounter count;
  count.addToken(false, true, true);
  count.beginLine();
  count.addToken(false, true, false);
  count.addToken(true, true, false);
  EXPECT_EQ(count.result().words, 2u);
  EXPECT_FALSE(readingSpeedHasWordBoundaries("zh-Hans"));
  EXPECT_TRUE(readingSpeedNeedsSegmentation(0x3042));
}

#include "src/util/ReaderSchedule.h"

TEST(ReaderSchedule, MidnightManualOverrideAndNextBoundary) {
  ReaderSchedule schedule;
  uint8_t dark = 0;
  EXPECT_FALSE(schedule.update(true, 22, 7, -1, dark));
  EXPECT_TRUE(schedule.update(true, 22, 7, 22, dark));
  EXPECT_EQ(dark, 1);
  dark = 0;
  EXPECT_FALSE(schedule.update(true, 22, 7, 2, dark));
  EXPECT_EQ(dark, 0);
  EXPECT_FALSE(schedule.update(true, 22, 7, 7, dark));
  EXPECT_TRUE(schedule.update(true, 22, 7, 23, dark));
  EXPECT_TRUE(schedule.update(true, 22, 7, 8, dark));
}
TEST(ReaderSchedule, DaytimeAndDisabledIntervals) {
  ReaderSchedule schedule;
  uint8_t dark = 0;
  EXPECT_FALSE(schedule.update(false, 8, 16, 10, dark));
  EXPECT_FALSE(schedule.update(true, 8, 8, 10, dark));
  EXPECT_TRUE(schedule.update(true, 8, 16, 10, dark));
  EXPECT_TRUE(schedule.update(true, 8, 16, 16, dark));
  EXPECT_EQ(dark, 0);
}

TEST(ReadingPace, BookEstimateSharesMinimumsAndRoundsUpToFiveMinutes) {
  EXPECT_EQ(estimatedBookRemainingMs(599999, 50), 0u);
  EXPECT_EQ(estimatedBookRemainingMs(600000, 4), 0u);
  EXPECT_EQ(estimatedBookRemainingMs(600000, 50), 600000u);
  EXPECT_EQ(estimatedBookRemainingMs(600001, 50), 900000u);
  EXPECT_EQ(estimatedBookRemainingMs(600001, 100), 0u);
  EXPECT_EQ(estimatedBookRemainingMs(UINT64_MAX, 5), 0u);
}

TEST(ReadingPace, InlineStyleDoesNotSplitTheWord) {
  ReadingSpeedWordCounter count;
  count.addToken(false, true, false);
  count.addToken(false, true, false);
  count.addToken(true, true, false);
  EXPECT_EQ(2u, count.result().words);
}
