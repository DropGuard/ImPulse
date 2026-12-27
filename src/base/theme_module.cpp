module;
#include "themefwd.h"
#include "qtvaluefwd.h"
#include <span>

export module impulse.theme;

export {
    using ::ColorScheme;
    using ::ColorSchemes;
    // The declarative table of theme colors: one row per persisted color role.
    // loadTheme/saveTheme loop over it; a junk color from a hand-edited theme
    // file falls back to the row default (same contract as preferences_module.cpp).
    // Both member pointers ride together because ColorScheme re-declares the
    // base roles instead of inheriting them.
    struct ThemeColorDesc {
        const char *key;
        const char *def;
        QColor BaseColorScheme::*base;
        QColor ColorScheme::*scheme;
    };

    std::span<const ThemeColorDesc> themeColors();

    class ThemeStore {
      public:
        static ColorScheme fromBase(const BaseColorScheme &base);
        static ColorScheme colorScheme(ColorSchemes name);
    };
}
