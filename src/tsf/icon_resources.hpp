#pragma once

// Numeric icon resource identifiers for FusionTsf.dll.
// IDI_FUSION_BRAND must stay the lowest icon group resource ID in FusionTsf.rc:
// Windows icon index 0 (passed to RegisterProfile) resolves to that first icon group.
#define IDI_FUSION_BRAND 1001
#define IDI_FUSION_SHUANGPIN 1002
#define IDI_FUSION_PINYIN 1003
#define IDI_FUSION_ENGLISH 1004

// Dark-on-light comparison family (white tile, dark type) for on-device comparison.
#define IDI_FUSION_DARK_SHUANGPIN 1102
#define IDI_FUSION_DARK_PINYIN 1103
#define IDI_FUSION_DARK_ENGLISH 1104

// High Contrast comparison family (white type with dark outline, for dark HC palettes).
#define IDI_FUSION_HC_SHUANGPIN 1202
#define IDI_FUSION_HC_PINYIN 1203
#define IDI_FUSION_HC_ENGLISH 1204
