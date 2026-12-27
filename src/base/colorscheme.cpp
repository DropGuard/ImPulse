module;
#include "colorscheme.h"

module impulse.theme;

ColorScheme ThemeStore::fromBase(const BaseColorScheme &base) {
    ColorScheme scheme;
    scheme.background = base.background;
    scheme.background_fullscreen = base.background_fullscreen;
    scheme.text = base.text;
    scheme.icons = base.icons;
    scheme.widget = base.widget;
    scheme.widget_border = base.widget_border;
    scheme.accent = base.accent;
    scheme.folderview = base.folderview;
    scheme.folderview_topbar = base.folderview_topbar;
    scheme.overlay = base.overlay;
    scheme.overlay_text = base.overlay_text;
    scheme.scrollbar = base.scrollbar;
    scheme.tid = base.tid;

    if(scheme.widget.valueF() <= 0.45f) { // dark theme
        // top bar buttons
        scheme.panel_button.setHsv(scheme.folderview_topbar.hue(), scheme.folderview_topbar.saturation(),
                                   qMin(scheme.folderview_topbar.value() + 20, 255));
        scheme.panel_button_hover.setHsv(scheme.folderview_topbar.hue(), scheme.folderview_topbar.saturation(),
                                         qMin(scheme.folderview_topbar.value() + 26, 255));
        scheme.panel_button_pressed.setHsv(scheme.folderview_topbar.hue(), scheme.folderview_topbar.saturation(),
                                           qMin(scheme.folderview_topbar.value() + 15, 255));
        scheme.folderview_hc.setHsv(scheme.folderview.hue(), scheme.folderview.saturation(),
                                    qMin(scheme.folderview.value() + 12, 255));
        scheme.folderview_hc2.setHsv(scheme.folderview.hue(), scheme.folderview.saturation(),
                                     qMin(scheme.folderview.value() + 28, 255));
        scheme.folderview_button_pressed = scheme.folderview_hc;
        scheme.folderview_button_hover = scheme.folderview_hc2;
        // regular buttons - from widget background
        scheme.button.setHsv(scheme.widget.hue(), scheme.widget.saturation(), qMin(scheme.widget.value() + 21, 255));
        scheme.button_hover = QColor(scheme.button.lighter(112));
        scheme.button_pressed = QColor(scheme.button.darker(112));
        scheme.scrollbar_hover = scheme.scrollbar.lighter(120);
        // text
        scheme.text_hc = QColor(scheme.text.lighter(110));
        scheme.text_hc2 = QColor(scheme.text.lighter(118));
        scheme.text_lc = QColor(scheme.text.darker(115));
        scheme.text_lc2 = QColor(scheme.text.darker(160));
    } else { // light theme
        // top bar buttons
        scheme.panel_button.setHsv(scheme.folderview_topbar.hue(), scheme.folderview_topbar.saturation(),
                                   qMax(scheme.folderview_topbar.value() - 30, 0));
        scheme.panel_button_hover.setHsv(scheme.folderview_topbar.hue(), scheme.folderview_topbar.saturation(),
                                         qMax(scheme.folderview_topbar.value() - 45, 0));
        scheme.panel_button_pressed.setHsv(scheme.folderview_topbar.hue(), scheme.folderview_topbar.saturation(),
                                           qMax(scheme.folderview_topbar.value() - 55, 0));
        scheme.folderview_hc.setHsv(scheme.folderview.hue(), scheme.folderview.saturation(),
                                    qMax(scheme.folderview.value() - 25, 0));
        scheme.folderview_hc2.setHsv(scheme.folderview.hue(), scheme.folderview.saturation(),
                                     qMax(scheme.folderview.value() - 60, 0));
        scheme.folderview_button_pressed = scheme.folderview_hc2;
        scheme.folderview_button_hover = scheme.folderview_hc;
        // regular buttons - from widget background
        scheme.button.setHsv(scheme.widget.hue(), scheme.widget.saturation(), qMax(scheme.widget.value() - 42, 0));
        scheme.button_hover = QColor(scheme.button.darker(106));
        scheme.button_pressed = QColor(scheme.button.darker(118));
        scheme.scrollbar_hover = scheme.scrollbar.darker(120);
        // text
        scheme.text_hc = QColor(scheme.text.darker(104));
        scheme.text_hc2 = QColor(scheme.text.darker(112));
        scheme.text_lc = QColor(scheme.text.lighter(130));
        scheme.text_lc2 = QColor(scheme.text.lighter(160));
    }
    // misc
    scheme.input_field_focus = QColor(scheme.accent);
    return scheme;
}
