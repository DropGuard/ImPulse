#pragma once

// Document and Grid inherit Global. Inspect overrides Document while zoomed.
enum class Scope {
    Global,
    Document,
    Grid,
    Inspect
};
constexpr Scope kAllScopes[] = {Scope::Global, Scope::Document, Scope::Grid, Scope::Inspect};

enum class ActionRequirement {
    Unrestricted,
    ImageView,
    DocumentEdit
};

class Keymap;
struct ShortcutBinding;
struct InspectKeys;
