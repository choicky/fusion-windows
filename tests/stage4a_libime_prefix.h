// Test-only bridge: Windows annotation/complex macros collide with LibIME enums.
#pragma once
#pragma push_macro("IN")
#pragma push_macro("I")
#undef IN
#undef I
#include <libime/pinyin/pinyinencoder.h>
#include <libime/pinyin/shuangpinprofile.h>
#pragma pop_macro("I")
#pragma pop_macro("IN")
