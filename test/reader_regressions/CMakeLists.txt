add_executable(reader_regressions_test
  BookmarkStoreTest.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/ReaderInputAndScalingTest.cpp
  DictionaryFontSelectionTest.cpp
  DitherAllocationTest.cpp
  FsHelpersCaseTest.cpp
  HighlightTextMatcherTest.cpp
  ImageCacheFormatTest.cpp
  ImageDitherTest.cpp
  ImageSafetyTest.cpp
  ReadingSessionLogTest.cpp
  RubyCjkLayoutTest.cpp
  TextBlockSerializationTest.cpp
  TextSettingsPreviewKeyTest.cpp
  TokenBoundaryTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/blocks/TextBlock.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageDimsProbe.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageToFramebufferDecoder.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Epub/Epub/hyphenation/HyphenationCommon.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/MiniBidi/BidiUtils.cpp
  ${REPO_ROOT}/lib/MiniBidi/minibidi.c
  fakes/BookIdentityFake.cpp
)

target_include_directories(reader_regressions_test BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/fakes
  ${CMAKE_CURRENT_BINARY_DIR}
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/MiniBidi
)

target_link_libraries(reader_regressions_test PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(reader_regressions_test)

# Compile the production input and JPEG range calculations without device drivers.
set(reader_utils ${REPO_ROOT}/src/activities/reader/ReaderUtils.h)
set(jpeg_converter ${REPO_ROOT}/lib/Epub/Epub/converters/JpegToFramebufferConverter.cpp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${reader_utils} ${jpeg_converter})
function(reader_fragment source start_marker end_marker output)
  file(READ "${source}" content)
  string(FIND "${content}" "${start_marker}" start)
  string(SUBSTRING "${content}" ${start} -1 fragment)
  string(FIND "${fragment}" "${end_marker}" end)
  if(start LESS 0 OR end LESS 0)
    message(FATAL_ERROR "Missing reader regression fragment in ${source}")
  endif()
  string(SUBSTRING "${fragment}" 0 ${end} fragment)
  set(${output} "${fragment}" PARENT_SCOPE)
endfunction()
reader_fragment(${reader_utils} "struct PageTurnResult" "struct TouchPageTurn" DETECT_TURN)
reader_fragment(${jpeg_converter} "const auto sourceX =" "for (int dstY =" JPEG_RANGE)
configure_file(ReaderInputAndScalingTest.cpp.in ReaderInputAndScalingTest.cpp @ONLY)

add_executable(ReadingPaceTest ReadingPaceTest.cpp)
target_link_libraries(ReadingPaceTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ReadingPaceTest)
