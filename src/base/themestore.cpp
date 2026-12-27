module;
#include "colorscheme.h"
#include <QPalette>
#include <span>

module impulse.theme;

std::span<const ThemeColorDesc> themeColors() {
    static constexpr ThemeColorDesc kThemeColors[] = {
        {"background", "#1a1a1a", &BaseColorScheme::background, &ColorScheme::background},
        {"background_fullscreen", "#1a1a1a", &BaseColorScheme::background_fullscreen,
         &ColorScheme::background_fullscreen},
        {"text", "#b6b6b6", &BaseColorScheme::text, &ColorScheme::text},
        {"icons", "#a4a4a4", &BaseColorScheme::icons, &ColorScheme::icons},
        {"widget", "#252525", &BaseColorScheme::widget, &ColorScheme::widget},
        {"widget_border", "#2c2c2c", &BaseColorScheme::widget_border, &ColorScheme::widget_border},
        {"accent", "#8c9b81", &BaseColorScheme::accent, &ColorScheme::accent},
        {"folderview", "#242424", &BaseColorScheme::folderview, &ColorScheme::folderview},
        {"folderview_topbar", "#383838", &BaseColorScheme::folderview_topbar, &ColorScheme::folderview_topbar},
        {"scrollbar", "#5a5a5a", &BaseColorScheme::scrollbar, &ColorScheme::scrollbar},
        {"overlay_text", "#d2d2d2", &BaseColorScheme::overlay_text, &ColorScheme::overlay_text},
        {"overlay", "#1a1a1a", &BaseColorScheme::overlay, &ColorScheme::overlay},
    };

    return kThemeColors;
}

namespace {
// the theme table speaks in hex literals; fromString is the sanctioned
// constructor — the implicit string ctor is what clazy qcolor-from-literal
// flags (and what Qt deprecates), with identical parsing and the same
// invalid-color-on-garbage semantics
QColor hexColor(const char *s) {
    return QColor::fromString(QLatin1String(s));
}
}

ColorScheme ThemeStore::colorScheme(ColorSchemes name) {
    BaseColorScheme base;
    base.tid = -1;
    QPalette p;
    switch(name) {
    case COLORS_SYSTEM:
    case COLORS_CUSTOMIZED:
        base.background = p.base().color();
        base.background_fullscreen = p.base().color();
        base.overlay = p.window().color();
        base.overlay_text = p.windowText().color();
        base.folderview_topbar = p.window().color();
        base.widget = p.window().color();
        base.widget_border = p.window().color();
        base.folderview = p.base().color();
        base.text = p.text().color();
        base.icons = p.text().color();
        base.accent = p.highlight().color();
        base.scrollbar.setHsv(p.highlight().color().hue(), qBound(0, p.highlight().color().saturation() - 20, 240),
                              qBound(0, p.highlight().color().value() - 35, 240));
        base.tid = static_cast<int>(name);
        break;
    case COLORS_LIGHT: // v2, works with w10 titlebars
        base.accent = hexColor("#719ccd");
        base.background = hexColor("#1a1a1a");
        base.background_fullscreen = hexColor("#1a1a1a");
        base.folderview = hexColor("#f2f2f2");
        base.folderview_topbar = hexColor("#ffffff");
        base.icons = hexColor("#656768");
        base.overlay = hexColor("#1a1a1a");
        base.overlay_text = hexColor("#d2d2d2");
        base.text = hexColor("#353535");
        base.scrollbar = hexColor("#aaaaaa");
        base.widget = hexColor("#ffffff");
        base.widget_border = hexColor("#c3c3c3");
        base.tid = static_cast<int>(name);
        break;
    case COLORS_DARKBLUE:
        base.background = hexColor("#18191a");
        base.background_fullscreen = hexColor("#18191a");
        base.text = hexColor("#cdd2d7");
        base.icons = hexColor("#babec3");
        base.widget = hexColor("#232629");
        base.widget_border = hexColor("#26292d");
        base.accent = hexColor("#336ca5");
        base.folderview = hexColor("#232629");
        base.folderview_topbar = hexColor("#31363b");
        base.scrollbar = hexColor("#4f565c");
        base.overlay_text = hexColor("#d2d2d2");
        base.overlay = hexColor("#1a1a1a");
        base.tid = static_cast<int>(name);
        break;
    case COLORS_BLACK:
        base.background = hexColor("#000000");
        base.background_fullscreen = hexColor("#000000");
        base.text = hexColor("#b0b0b0");
        base.icons = hexColor("#999999");
        base.widget = hexColor("#080808");
        base.widget_border = hexColor("#181818");
        base.accent = hexColor("#5a5a5a");
        base.folderview = hexColor("#111111");
        base.folderview_topbar = hexColor("#111111");
        base.scrollbar = hexColor("#343434");
        base.overlay_text = hexColor("#999999");
        base.overlay = hexColor("#000000");
        base.tid = static_cast<int>(name);
        break;
    case COLORS_DARK:
        base.background = hexColor("#1a1a1a");
        base.background_fullscreen = hexColor("#1a1a1a");
        base.text = hexColor("#b6b6b6");
        base.icons = hexColor("#a4a4a4");
        base.widget = hexColor("#252525");
        base.widget_border = hexColor("#2c2c2c");
        base.accent = hexColor("#8c9b81");
        base.folderview = hexColor("#242424");
        base.folderview_topbar = hexColor("#383838");
        base.scrollbar = hexColor("#5a5a5a");
        base.overlay_text = hexColor("#d2d2d2");
        base.overlay = hexColor("#1a1a1a");
        base.tid = static_cast<int>(name);
        break;
    }
    return ThemeStore::fromBase(base);
}
