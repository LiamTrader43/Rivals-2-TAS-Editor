// The layout of one player's sampled input (147 bits), decoded from
// captures; see docs/NOTES.md, "Player input". Shared by the overlay's input
// panels, the piano roll and the project's movie editing.
#pragma once

#include <cstdint>

namespace inputs
{

// Action bits are numbered LSB-first within each byte of the sampled input.
struct Action
{
    const char* label;
    const char* shortLabel;  // piano roll column
    int bit;
};

constexpr Action kActions[] = {
    { "Jump", "Jmp", 76 },    { "Attack", "Atk", 79 },  { "Special", "Spc", 82 },
    { "Strong", "Str", 81 },  { "Shield", "Shd", 86 },  { "Parry", "Pry", 73 },
    { "Grab", "Grb", 75 },    { "Taunt 1", "T1", 93 },  { "Taunt 2", "T2", 95 },
};
constexpr int kActionCount = sizeof(kActions) / sizeof(kActions[0]);
constexpr int kShieldIndex = 4;
constexpr int kFlickToggle = kActionCount;  // "Flick": hard stick direction
constexpr int kToggleCount = kActionCount + 1;

constexpr int kBitRightHard = 72;
constexpr int kBitLeftHard = 74;
constexpr int kBitDownHard = 78;
constexpr int kBitUpHard = 92;
constexpr int kActionBitsBegin = 72;
constexpr int kActionBitsEnd = 96;  // control settings start here; never touched

inline uint32_t GetBits(const uint8_t* bytes, int start, int width)
{
    uint32_t value = 0;
    for (int i = 0; i < width; ++i)
        value |= static_cast<uint32_t>((bytes[(start + i) / 8] >> ((start + i) % 8)) & 1) << i;
    return value;
}

inline void PutBits(uint8_t* bytes, int start, int width, uint32_t value)
{
    for (int i = 0; i < width; ++i)
    {
        int k = start + i;
        uint8_t mask = static_cast<uint8_t>(1u << (k % 8));
        bytes[k / 8] = static_cast<uint8_t>(((value >> i) & 1) ? (bytes[k / 8] | mask) : (bytes[k / 8] & ~mask));
    }
}

// The first 72 bits are eight analog axes, 9 bits each in stream order (the
// bitwriter is MSB-first): a zero bit, a sign bit (1 = positive or zero),
// then a 7-bit magnitude. -127..127. Re-encodes every captured controller
// sample exactly.
enum Axis
{
    kLeftX = 0,
    kLeftY = 1,     // up = +
    kRightX = 2,    // the right stick: the game applies the player's
    kRightY = 3,    // right-stick setting (aerials, strongs, ...) itself
    kLeftTrigger = 4,
    kRightTrigger = 5,
    kLeftXCopy = 6,  // the left stick again
    kLeftYCopy = 7,
    kAxisCount = 8,
};
constexpr int kAxisBits = 9;

inline int GetAxis(const uint8_t* bytes, int axis)
{
    uint32_t field = 0;
    for (int i = 0; i < kAxisBits; ++i)
    {
        int k = axis * kAxisBits + i;
        field = (field << 1) | ((bytes[k / 8] >> (7 - k % 8)) & 1);
    }
    int magnitude = static_cast<int>(field & 0x7f);
    return (field & 0x80) ? magnitude : -magnitude;
}

inline void PutAxis(uint8_t* bytes, int axis, int value)
{
    if (value > 127) value = 127;
    if (value < -127) value = -127;
    uint32_t field = (value >= 0 ? 0x80u : 0u) | static_cast<uint32_t>(value < 0 ? -value : value);
    for (int i = 0; i < kAxisBits; ++i)
    {
        int k = axis * kAxisBits + i;
        uint8_t mask = static_cast<uint8_t>(0x80u >> (k % 8));
        bool set = (field >> (kAxisBits - 1 - i)) & 1;
        bytes[k / 8] = static_cast<uint8_t>(set ? (bytes[k / 8] | mask) : (bytes[k / 8] & ~mask));
    }
}

// The left stick, kept in both of its copies.
inline void PutLeftStick(uint8_t* bytes, int x, int y)
{
    PutAxis(bytes, kLeftX, x);
    PutAxis(bytes, kLeftY, y);
    PutAxis(bytes, kLeftXCopy, x);
    PutAxis(bytes, kLeftYCopy, y);
}

// One of the piano roll's toggle columns (kActions, then Flick) on `bytes`.
inline bool ToggleOn(const uint8_t* bytes, int toggle)
{
    if (toggle < kActionCount)
        return GetBits(bytes, kActions[toggle].bit, 1) != 0;
    return GetBits(bytes, kBitRightHard, 1) || GetBits(bytes, kBitLeftHard, 1) || GetBits(bytes, kBitDownHard, 1) ||
           GetBits(bytes, kBitUpHard, 1);
}

// Sets a toggle. Flick sets the hard-direction bits the left stick points
// in (none for a stick short of the edge), like the input panels do. Shield
// also drives the right trigger, as a real controller's shield press does.
inline void SetToggle(uint8_t* bytes, int toggle, bool on)
{
    if (toggle < kActionCount)
    {
        PutBits(bytes, kActions[toggle].bit, 1, on ? 1 : 0);
        if (toggle == kShieldIndex)
            PutAxis(bytes, kRightTrigger, on ? 127 : 0);
        return;
    }
    int x = GetAxis(bytes, kLeftX), y = GetAxis(bytes, kLeftY);
    PutBits(bytes, kBitRightHard, 1, on && x >= 120 ? 1 : 0);
    PutBits(bytes, kBitLeftHard, 1, on && x <= -120 ? 1 : 0);
    PutBits(bytes, kBitUpHard, 1, on && y >= 120 ? 1 : 0);
    PutBits(bytes, kBitDownHard, 1, on && y <= -120 ? 1 : 0);
}

// No buttons, sticks and triggers at rest; the control-settings bits are
// left as they were.
inline void Neutralize(uint8_t* bytes)
{
    for (int axis = 0; axis < kAxisCount; ++axis)
        PutAxis(bytes, axis, 0);
    for (int bit = kActionBitsBegin; bit < kActionBitsEnd; ++bit)
        PutBits(bytes, bit, 1, 0);
}

}  // namespace inputs
