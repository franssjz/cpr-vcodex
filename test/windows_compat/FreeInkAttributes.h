#pragma once
// The SDK marks a list drawing helper as noinline using GCC syntax.
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__attribute__)
#define __attribute__(x)
#endif
