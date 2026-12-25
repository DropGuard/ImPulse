#pragma once

// Categories organize Controls. The preferred scope places new bindings,
// while availability says whether a command can also act on a folder selection.

#include <QString>

// scope/policy/flag live with the keymap's other public vocabulary
#include "components/actionmanager/actionmanager.h"

struct ActionDesc {
    const char *name = nullptr;     // the registry name: stable, never translated
    const char *display = nullptr;  // what the UI shows (translated at use)
    const char *category = nullptr; // grouping for the shortcut chooser
    Scope home = Scope::Document;   // preferred scope for a new binding
    enum class Policy : unsigned char {
        User,    // the editor may rebind it freely
        System,  // destructive / the way out: visible, rebind needs a confirm
        Reserved // internal action, invoked by the UI and fixed keys only
    } policy = Policy::User;
    bool subjectChanging = false; // a walk here swaps the file under a surface
    ActionRequirement requirement = ActionRequirement::Unrestricted;

    // Grid commands act on the folder selection, even when a document is open.
    constexpr bool bindableIn(Scope scope) const {
        if(policy == Policy::Reserved || (home == Scope::Grid && scope != Scope::Grid))
            return false;
        return scope != Scope::Grid || requirement == ActionRequirement::Unrestricted;
    }
};

struct DefaultBinding {
    const char *action = nullptr;
    Scope scope = Scope::Global;
    const char *token = nullptr;
};

namespace ActionTable {

constexpr ActionDesc MAKE(const char *name, const char *display, const char *category, Scope home,
                          ActionDesc::Policy policy, bool subjectChanging,
                          ActionRequirement requirement = ActionRequirement::Unrestricted) {
    ActionDesc d;
    d.name = name;
    d.display = display;
    d.category = category;
    d.home = home;
    d.policy = policy;
    d.subjectChanging = subjectChanging;
    d.requirement = requirement;
    return d;
}

// ---- the actions ------------------------------------------------------------

constexpr ActionDesc kActions[] = {
    MAKE("nextImage", "Next image", "Navigation", Scope::Document, ActionDesc::Policy::User, true,
         ActionRequirement::ImageView),
    MAKE("prevImage", "Previous image", "Navigation", Scope::Document, ActionDesc::Policy::User, true,
         ActionRequirement::ImageView),
    MAKE("toggleFullscreen", "Toggle fullscreen", "View", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("fitWindow", "Fit window", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("fitWidth", "Fit width", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("fitNormal", "Original size", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("nextFitMode", "Next fit mode", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("playPauseOrFit", "Play or pause / toggle fit", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("resize", "Resize", "Edit", Scope::Document, ActionDesc::Policy::User, false, ActionRequirement::DocumentEdit),
    MAKE("rotateRight", "Rotate right", "Edit", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::DocumentEdit),
    MAKE("rotateLeft", "Rotate left", "Edit", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::DocumentEdit),
    MAKE("scrollOrVolumeUp", "Scroll up / volume up", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("scrollOrVolumeDown", "Scroll down / volume down", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("scrollLeft", "Scroll left", "View", Scope::Inspect, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("scrollRight", "Scroll right", "View", Scope::Inspect, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("zoomIn", "Zoom in", "View", Scope::Document, ActionDesc::Policy::User, false, ActionRequirement::ImageView),
    MAKE("zoomOut", "Zoom out", "View", Scope::Document, ActionDesc::Policy::User, false, ActionRequirement::ImageView),
    MAKE("zoomInCursor", "Zoom in at cursor", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("zoomOutCursor", "Zoom out at cursor", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("open", "Open file", "File", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("setWallpaper", "Set as wallpaper", "File", Scope::Document, ActionDesc::Policy::User, false),
    MAKE("crop", "Crop", "Edit", Scope::Document, ActionDesc::Policy::User, false, ActionRequirement::DocumentEdit),
    MAKE("removeFile", "Delete permanently", "File", Scope::Global, ActionDesc::Policy::System, true),
    MAKE("copyFile", "Copy to folder", "File", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("moveFile", "Move to folder", "File", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("jumpToFirst", "First image", "Navigation", Scope::Document, ActionDesc::Policy::User, true),
    MAKE("jumpToLast", "Last image", "Navigation", Scope::Document, ActionDesc::Policy::User, true),
    MAKE("openSettings", "Preferences", "Window", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("closeFullScreenOrExit", "Close fullscreen / quit", "Window", Scope::Global, ActionDesc::Policy::Reserved,
         true),
    MAKE("exit", "Quit", "Window", Scope::Global, ActionDesc::Policy::System, true),
    MAKE("flipH", "Flip horizontally", "Edit", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::DocumentEdit),
    MAKE("flipV", "Flip vertically", "Edit", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::DocumentEdit),
    MAKE("frameStep", "Next frame", "Playback", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("frameStepBack", "Previous frame", "Playback", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("toggleFolderView", "Switch image / folder view", "View", Scope::Document, ActionDesc::Policy::User, true),
    MAKE("moveToTrash", "Move to trash", "File", Scope::Global, ActionDesc::Policy::System, true),
    MAKE("reloadImage", "Reload image", "File", Scope::Document, ActionDesc::Policy::User, false),
    MAKE("copyFileClipboard", "Copy file to clipboard", "File", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("copyPathClipboard", "Copy path to clipboard", "File", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("renameFile", "Rename", "File", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("contextMenu", "Context menu", "Window", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("toggleTransparencyGrid", "Transparency grid", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("sortByName", "Sort by name", "Grid", Scope::Grid, ActionDesc::Policy::User, false),
    MAKE("sortByTime", "Sort by time", "Grid", Scope::Grid, ActionDesc::Policy::User, false),
    MAKE("sortBySize", "Sort by size", "Grid", Scope::Grid, ActionDesc::Policy::User, false),
    MAKE("toggleImageInfo", "Image information", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("toggleShuffle", "Shuffle", "Navigation", Scope::Document, ActionDesc::Policy::User, true),
    MAKE("toggleScalingFilter", "Scaling filter", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("toggleMute", "Mute", "Playback", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("toggleSlideshow", "Slideshow", "Navigation", Scope::Document, ActionDesc::Policy::User, true),
    MAKE("showInDirectory", "Show in file manager", "File", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("quickCopy", "Quick copy", "File", Scope::Document, ActionDesc::Policy::User, false),
    MAKE("goUp", "Parent folder", "Navigation", Scope::Grid, ActionDesc::Policy::User, true),
    MAKE("undoEdit", "Undo", "Edit", Scope::Document, ActionDesc::Policy::User, false, ActionRequirement::DocumentEdit),
    MAKE("nextDirectory", "Next folder", "Navigation", Scope::Document, ActionDesc::Policy::User, true,
         ActionRequirement::ImageView),
    MAKE("prevDirectory", "Previous folder", "Navigation", Scope::Document, ActionDesc::Policy::User, true,
         ActionRequirement::ImageView),
    MAKE("seekVideoForward", "Seek forward", "Playback", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("seekVideoBackward", "Seek back", "Playback", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("lockZoom", "Lock zoom", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("lockView", "Lock zoom and position", "View", Scope::Document, ActionDesc::Policy::User, false,
         ActionRequirement::ImageView),
    MAKE("print", "Print", "Edit", Scope::Document, ActionDesc::Policy::User, false),
    MAKE("toggleFullscreenInfoBar", "Fullscreen info bar", "Window", Scope::Global, ActionDesc::Policy::User, false),
    MAKE("pasteFile", "Paste image", "File", Scope::Document, ActionDesc::Policy::User, false),
    MAKE("pasteFilesHere", "Paste files here", "File", Scope::Grid, ActionDesc::Policy::User, false),
    MAKE("gridSelectNext", "Select next", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridSelectPrev", "Select previous", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridSelectAbove", "Select above", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridSelectBelow", "Select below", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridPageUp", "Page up", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridPageDown", "Page down", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridSelectFirst", "Select first", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridSelectLast", "Select last", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
    MAKE("gridSelectAll", "Select all", "Grid", Scope::Grid, ActionDesc::Policy::User, false),
    MAKE("gridOpen", "Open selected", "Grid", Scope::Grid, ActionDesc::Policy::Reserved, false),
};

// ---- the default bindings ---------------------------------------------------

// Project these with the editable keys, but never serialize or edit them.
constexpr DefaultBinding kFixedBindings[] = {
    {"closeFullScreenOrExit", Scope::Global, "Esc"},
    {"toggleFolderView", Scope::Document, "Enter"},
    {"gridSelectPrev", Scope::Grid, "Left"},
    {"gridSelectNext", Scope::Grid, "Right"},
    {"gridSelectAbove", Scope::Grid, "Up"},
    {"gridSelectBelow", Scope::Grid, "Down"},
    {"gridPageUp", Scope::Grid, "PgUp"},
    {"gridPageDown", Scope::Grid, "PgDown"},
    {"gridSelectFirst", Scope::Grid, "Home"},
    {"gridSelectLast", Scope::Grid, "End"},
    {"gridOpen", Scope::Grid, "Enter"},
};

constexpr DefaultBinding kDefaultBindings[] = {
    {"toggleFullscreen", Scope::Global, "F"},
    {"toggleFullscreen", Scope::Global, "F11"},
    {"toggleFullscreen", Scope::Global, "LMB_DoubleClick"},
    {"open", Scope::Global, "Ctrl+O"},
    {"exit", Scope::Global, "Ctrl+Q"},
    {"moveToTrash", Scope::Global, "Del"},
    {"removeFile", Scope::Global, "Shift+Del"},
    {"copyFileClipboard", Scope::Global, "Ctrl+C"},
    {"copyPathClipboard", Scope::Global, "Ctrl+Shift+C"},
    {"renameFile", Scope::Global, "F2"},
    {"contextMenu", Scope::Global, "Menu"},
    {"showInDirectory", Scope::Global, "Ctrl+D"},
    {"toggleFullscreenInfoBar", Scope::Global, "Shift+F"},
    {"openSettings", Scope::Global, "P"},
    {"nextImage", Scope::Document, "Right"},
    {"prevImage", Scope::Document, "Left"},
    {"nextImage", Scope::Document, "XButton2"},
    {"prevImage", Scope::Document, "XButton1"},
    {"nextImage", Scope::Document, "WheelDown"},
    {"prevImage", Scope::Document, "WheelUp"},
    {"prevImage", Scope::Document, "PgUp"},
    {"nextImage", Scope::Document, "PgDown"},
    {"prevImage", Scope::Document, "K"},
    {"nextImage", Scope::Document, "J"},
    {"playPauseOrFit", Scope::Document, "Space"},
    {"nextFitMode", Scope::Document, "Shift+Space"},
    {"fitWindow", Scope::Document, "1"},
    {"fitWidth", Scope::Document, "2"},
    {"fitNormal", Scope::Document, "3"},
    {"resize", Scope::Document, "R"},
    {"flipH", Scope::Document, "H"},
    {"flipV", Scope::Document, "V"},
    {"copyFile", Scope::Document, "C"},
    {"moveFile", Scope::Document, "M"},
    {"quickCopy", Scope::Document, "L"},
    {"contextMenu", Scope::Document, "RMB"},
    {"pasteFile", Scope::Document, "Ctrl+V"},
    {"toggleFolderView", Scope::Document, "Backspace"},
    {"rotateRight", Scope::Document, "Ctrl+R"},
    {"rotateLeft", Scope::Document, "Ctrl+L"},
    {"zoomInCursor", Scope::Document, "Ctrl+WheelUp"},
    {"zoomOutCursor", Scope::Document, "Ctrl+WheelDown"},
    {"zoomIn", Scope::Document, "="},
    {"zoomIn", Scope::Document, "Ctrl+="},
    {"zoomIn", Scope::Document, "+"},
    {"zoomIn", Scope::Document, "Ctrl++"},
    {"zoomOut", Scope::Document, "-"},
    {"zoomOut", Scope::Document, "Ctrl+-"},
    {"zoomOut", Scope::Document, "Ctrl+Down"},
    {"zoomIn", Scope::Document, "Ctrl+Up"},
    {"scrollOrVolumeUp", Scope::Document, "Up"},
    {"scrollOrVolumeDown", Scope::Document, "Down"},
    {"setWallpaper", Scope::Document, "W"},
    {"crop", Scope::Document, "X"},
    {"print", Scope::Document, "Ctrl+P"},
    {"jumpToFirst", Scope::Document, "Home"},
    {"jumpToLast", Scope::Document, "End"},
    {"seekVideoForward", Scope::Document, "Ctrl+Right"},
    {"seekVideoBackward", Scope::Document, "Ctrl+Left"},
    {"frameStepBack", Scope::Document, ","},
    {"frameStep", Scope::Document, "."},
    {"undoEdit", Scope::Document, "Ctrl+Z"},
    {"nextDirectory", Scope::Document, "Shift+Right"},
    {"prevDirectory", Scope::Document, "Shift+Left"},
    {"toggleSlideshow", Scope::Document, "`"},
    {"toggleShuffle", Scope::Document, "Ctrl+`"},
    {"toggleImageInfo", Scope::Document, "I"},
    {"reloadImage", Scope::Document, "F5"},
    {"goUp", Scope::Grid, "Backspace"},
    {"gridSelectAll", Scope::Grid, "Ctrl+A"},
    {"pasteFilesHere", Scope::Grid, "Ctrl+V"},
    {"scrollLeft", Scope::Inspect, "Left"},
    {"scrollRight", Scope::Inspect, "Right"},
};

// ---- what the compiler checks about the two tables ---------------------------
//
// Both tables are constexpr, so their consistency is a compile-time fact, and
// a row that breaks it fails the build of every file that includes this one.
// These replaced two text rules (R12b, R12c in architecture_rules.py) that
// re-parsed this file with regexes. Each check answers the index of the first
// offending binding, or -1; on failure GCC and clang print the comparison
// ("N == -1"), so N is the kDefaultBindings row to look at.

namespace Check {

constexpr bool same(const char *a, const char *b) {
    while(*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

// "Enter" claims two sequences (Return and keypad Enter), so it collides with
// a "Return" claim too
constexpr bool sameKey(const char *a, const char *b) {
    const auto enterish = [](const char *t) {
        return same(t, "Enter") || same(t, "Return");
    };
    return same(a, b) || (enterish(a) && enterish(b));
}

// R12b: both fixed and customizable bindings must name registered actions.
constexpr int firstUnregisteredBinding(const auto &bindings) {
    int i = 0;
    for(const DefaultBinding &b : bindings) {
        bool known = false;
        for(const ActionDesc &row : kActions)
            known = known || same(b.action, row.name);
        if(!known)
            return i;
        ++i;
    }
    return -1;
}

// Defaults may overlap between views. A duplicate within one table would
// silently replace a shipped binding before the user can edit it.
constexpr int firstDuplicateBinding() {
    for(size_t i = 0; i < std::size(kDefaultBindings); ++i) {
        const auto &binding = kDefaultBindings[i];
        for(size_t j = 0; j < i; ++j) {
            const auto &other = kDefaultBindings[j];
            if(binding.scope == other.scope && sameKey(binding.token, other.token))
                return static_cast<int>(i);
        }
    }
    return -1;
}

// the checks themselves must see a fault, or a pass says nothing
static_assert(same("Ctrl+O", "Ctrl+O") && !same("Ctrl+O", "Ctrl+") && !same("A", "B"));
static_assert(sameKey("Enter", "Return") && sameKey("F2", "F2") && !sameKey("F2", "F3"));

} // namespace Check

static_assert(Check::firstUnregisteredBinding(kFixedBindings) == -1);
static_assert(Check::firstUnregisteredBinding(kDefaultBindings) == -1,
              "kDefaultBindings[N] names an action that is not a row of kActions");
static_assert(Check::firstDuplicateBinding() == -1, "duplicate default shortcut in the same view");

// ---- derived views ----------------------------------------------------------
//
// The rows are the data; these are the three questions the UI asks of them.
// They live beside the table rather than in ActionManager so that any reader
// (the settings editor, the shortcut chooser, a future command palette) asks
// the same source — and so actionmanager.h does not have to know ActionDesc.

inline const ActionDesc *descFor(const QString &name) {
    for(const ActionDesc &row : kActions)
        if(name == QLatin1String(row.name))
            return &row;
    return nullptr;
}

} // namespace ActionTable
