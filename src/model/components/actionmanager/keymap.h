#pragma once
#include "actiontypes.h"
#include <QMap>
#include <QString>
#include <array>

struct ShortcutBinding {
    Scope scope = Scope::Document;
    QString token;
};

// A dialog edits a copy, including reset and conflict resolution. Only Apply
// publishes all scopes together to the live keyboard projection.
class Keymap {
  public:
    using Table = QMap<QString, QString>; // token -> action
    Table &operator[](Scope scope) {
        return m_tables[static_cast<size_t>(scope)];
    }
    const Table &operator[](Scope scope) const {
        return m_tables[static_cast<size_t>(scope)];
    }
    bool operator==(const Keymap &) const = default;

  private:
    std::array<Table, std::size(kAllScopes)> m_tables;
};

struct InspectKeys {
    bool arrows = false;
    bool pages = false;
    QString left;
    QString right;
    QString next;
    QString previous;
};
