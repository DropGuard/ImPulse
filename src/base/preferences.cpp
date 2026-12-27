module;
#include "settingdesc.h"
#include <QVariant>
#include <algorithm>
#include <optional>
#include <type_traits>

module impulse.preferences;

namespace {
template <class T> T settingDefault(const SettingDesc &d) {
    if constexpr(std::is_same_v<T, bool>)
        return d.defB;
    else if constexpr(std::is_same_v<T, int> || std::is_same_v<T, qlonglong>)
        return static_cast<T>(d.defI);
    else if constexpr(std::is_same_v<T, float> || std::is_same_v<T, double>)
        return static_cast<T>(d.defR);
    else
        return QString::fromUtf8(d.defS);
}

std::optional<qlonglong> readBoundedInteger(const QVariant &raw, const SettingDesc &d) {
    // QVariant::canConvert is lenient for QString->number (junk "converts" to
    // 0), so the ok flag decides: INI configs hand values back as strings, and
    // "3000" must convert while "banana" must not.
    bool ok = false;
    qlonglong v = raw.toLongLong(&ok);
    if(!ok)
        return std::nullopt;
    const bool outside = (d.hasLo && v < static_cast<qlonglong>(d.lo)) || (d.hasHi && v > static_cast<qlonglong>(d.hi));
    if(outside && d.resetOnRange)
        return std::nullopt;
    if(d.hasLo)
        v = std::max<qlonglong>(v, static_cast<qlonglong>(d.lo));
    if(d.hasHi)
        v = std::min<qlonglong>(v, static_cast<qlonglong>(d.hi));
    return v;
}

std::optional<double> readBoundedReal(const QVariant &raw, const SettingDesc &d) {
    bool ok = false;
    double v = raw.toDouble(&ok);
    if(!ok)
        return std::nullopt;
    const bool outside = (d.hasLo && v < d.lo) || (d.hasHi && v > d.hi);
    if(outside && d.resetOnRange)
        return std::nullopt;
    if(d.hasLo)
        v = std::max(v, d.lo);
    if(d.hasHi)
        v = std::min(v, d.hi);
    return v;
}
}

template <SettingValue T> T decodeSetting(const QVariant &raw, const SettingDesc &d) {
    if(!raw.isValid())
        return settingDefault<T>(d);
    if constexpr(std::is_same_v<T, bool>) {
        return raw.toBool();
    } else if constexpr(std::is_same_v<T, int> || std::is_same_v<T, qlonglong>) {
        const auto value = readBoundedInteger(raw, d);
        return value ? static_cast<T>(*value) : settingDefault<T>(d);
    } else if constexpr(std::is_same_v<T, float> || std::is_same_v<T, double>) {
        const auto value = readBoundedReal(raw, d);
        return value ? static_cast<T>(*value) : settingDefault<T>(d);
    } else {
        return raw.toString();
    }
}

template bool decodeSetting<bool>(const QVariant &, const SettingDesc &);
template int decodeSetting<int>(const QVariant &, const SettingDesc &);
template qlonglong decodeSetting<qlonglong>(const QVariant &, const SettingDesc &);
template float decodeSetting<float>(const QVariant &, const SettingDesc &);
template double decodeSetting<double>(const QVariant &, const SettingDesc &);
template QString decodeSetting<QString>(const QVariant &, const SettingDesc &);
