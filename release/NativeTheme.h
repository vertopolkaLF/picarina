#pragma once
// Match the packed Blood theme, including the user's UI scale.
static const uint32_t theme[] = {
    1000, 14, 0x1A1D25, 0x15181F, 0x0E1016, 0x383E4B, 0x78A8FF, 0xB5D2FF,
    0xF4F4F5, 0xB0B8C9, 0x949DB0, 0x30323B, 0x1C1D24, 0x41434D, 0xDFE1EA,
    0x1B2D4A, 0x162134, 0x32486A, 0x4589E8, 0xADCBF5
};
static_assert(sizeof(theme) == sizeof(NativePalette));
