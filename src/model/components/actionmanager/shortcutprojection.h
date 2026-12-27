#pragma once

#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <functional>

class QAction;
class QObject;
class QShortcut;
class QWidget;

// The Qt-side keyboard projection. ActionManager owns the keymap tables, the
// scope law and resolution; this class owns the widgets and QShortcuts that
// realize those tables in QShortcutMap. Surfaces are passed on every rebuild
// so the manager keeps their lifetime hooks, while the projected objects and
// the inspect hand-over live here.
class ShortcutProjection {
  public:
    ShortcutProjection(QObject *context, std::function<void(const QString &)> invoke,
                       std::function<bool(const QString &)> enabled);
    ~ShortcutProjection();

    // Global table -> QAction shortcut lists. Every registered action gets a
    // list (empty clears stale sequences).
    void reproject(QWidget *window, const QMap<QString, QString> &globalTable, const QMap<QString, QAction *> &actions);
    // Grid table -> QShortcuts parented to the grid surface.
    void rebuildGrid(QWidget *surface, const QMap<QString, QString> &gridTable);
    // Document and inspect share a surface. Apply availability after rebuilding both scopes.
    void rebuildDocument(QWidget *surface, const QMap<QString, QString> &documentTable,
                         const QMap<QString, QString> &inspectTable);
    // Surfaces died: Qt destroyed the child QShortcuts; drop the dangling
    // pointers without deleting them again.
    void forgetWindow();
    void forgetGrid();
    void forgetDocument();
    // Arming only flips enabled bits; no object is created or destroyed.
    void applyAvailability(bool inspectMode);

  private:
    struct SurfaceClaim {
        QShortcut *shortcut = nullptr;
        QString token;
        QString action;
    };

    void rebuildClaims(QWidget *surface, const QMap<QString, QString> &table, QList<SurfaceClaim> &claims);

    QObject *m_context;
    std::function<void(const QString &)> m_invoke;
    std::function<bool(const QString &)> m_enabled;
    QList<SurfaceClaim> m_gridProjections;
    QWidget *m_window = nullptr;
    QMap<QString, QString> m_globals;
    QList<QShortcut *> m_globalCommands;
    // Both document-surface claim sets store their source token: the hand-over
    // when inspection arms is per KEY, and a QShortcut does not remember which
    // table token produced it ("Enter" expands to two sequences, so squinting
    // at sc->key() would miss half the claim).
    QList<SurfaceClaim> m_documentProjections;
    // The inspect layer's own claim set, kept apart from documentProjections so
    // arming it is an enabled-bit flip instead of a rebuild. It is a SAME-KEY,
    // SAME-SURFACE variant: Left means prevImage normally and scrollLeft when
    // inspection is armed. Two live claims on one surface are ambiguous with
    // NEITHER firing (dispatch_probe_tests), so arming cannot be "add a second
    // claim" — it is "disable the document claim and enable the inspect one,
    // per shared key". QShortcut's enabled bit does exactly that, and unlike a
    // QAction's it has no trigger() path to swallow: invokeAction() bypasses
    // QShortcut entirely, so menus keep working while a scope is disarmed.
    QList<SurfaceClaim> m_inspectProjections;
};
