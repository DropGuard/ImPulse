#pragma once
#include <QtGlobal>

struct SettingDesc {
    enum class Kind : unsigned char {
        Bool,
        Int,
        Real,
        Str
    };
    const char *key = nullptr;
    Kind kind = Kind::Bool;
    // four parallel defaults instead of a union: switching a union's active
    // member is not a constant expression before C++20
    bool defB = false;
    qlonglong defI = 0;
    double defR = 0.0;
    const char *defS = nullptr;
    double lo = 0.0, hi = 0.0; // numeric clamp bounds
    bool hasLo = false, hasHi = false;
    // Two policies exist for a value outside [lo, hi] and they answer
    // differently: clamp moves it to the nearest legal value, reset discards it
    // for the default. Enum-valued settings want reset (an out-of-range mode is
    // a broken value, not a request for the last mode), a pixel size wants
    // clamp (60 is a real size that only overshot the panel minimum).
    bool resetOnRange = false;

    constexpr bool clamped() const {
        return hasLo || hasHi;
    }
};
