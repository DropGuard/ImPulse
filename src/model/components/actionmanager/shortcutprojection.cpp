#include "shortcutprojection.h"

#include <QAction>
#include <QKeySequence>
#include <QObject>
#include <QShortcut>
#include <QWidget>
#include <utility>

import impulse.input;

ShortcutProjection::ShortcutProjection(QObject *context, std::function<void(const QString &)> invoke,
                                       std::function<bool(const QString &)> enabled)
    : m_context(context), m_invoke(std::move(invoke)), m_enabled(std::move(enabled)) {
}

ShortcutProjection::~ShortcutProjection() = default;

void ShortcutProjection::reproject(QWidget *window, const QMap<QString, QString> &globalTable,
                                   const QMap<QString, QAction *> &actions) {
    if(window == m_window && globalTable == m_globals)
        return;
    m_window = window;
    m_globals = globalTable;
    QMap<QString, QList<QKeySequence>> projected;
    for(auto it = globalTable.constBegin(); it != globalTable.constEnd(); ++it) {
        if(isPointerToken(it.key()))
            continue; // pointer tokens never ride QShortcutMap
        projected[it.value()].append(sequencesForToken(it.key()));
    }
    for(auto it = actions.constBegin(); it != actions.constEnd(); ++it)
        it.value()->setShortcuts(projected.take(it.key()));

    // External commands have no registered QAction. Give each its own window shortcut.
    qDeleteAll(m_globalCommands);
    m_globalCommands.clear();
    if(!window)
        return;
    for(auto it = projected.cbegin(); it != projected.cend(); ++it) {
        auto *shortcut = new QShortcut(window);
        shortcut->setKeys(it.value());
        QObject::connect(shortcut, &QShortcut::activated, m_context, [this, action = it.key()] {
            m_invoke(action);
        });
        m_globalCommands.append(shortcut);
    }
}

void ShortcutProjection::rebuildClaims(QWidget *surface, const QMap<QString, QString> &table,
                                       QList<SurfaceClaim> &claims) {
    for(const auto &claim : std::as_const(claims))
        delete claim.shortcut;
    claims.clear();
    if(!surface)
        return;
    for(auto it = table.cbegin(); it != table.cend(); ++it) {
        if(isPointerToken(it.key()))
            continue;
        const auto sequences = sequencesForToken(it.key());
        for(const auto &seq : sequences) {
            auto *sc = new QShortcut(seq, surface);
            sc->setContext(Qt::WidgetWithChildrenShortcut);
            sc->setEnabled(false); // applyAvailability arms the winning claims
            QObject::connect(sc, &QShortcut::activated, m_context, [this, name = it.value()] {
                m_invoke(name);
            });
            claims.append({sc, it.key(), it.value()});
        }
    }
}

void ShortcutProjection::rebuildGrid(QWidget *surface, const QMap<QString, QString> &gridTable) {
    rebuildClaims(surface, gridTable, m_gridProjections);
}

void ShortcutProjection::rebuildDocument(QWidget *surface, const QMap<QString, QString> &documentTable,
                                         const QMap<QString, QString> &inspectTable) {
    rebuildClaims(surface, documentTable, m_documentProjections);
    rebuildClaims(surface, inspectTable, m_inspectProjections);
}

void ShortcutProjection::forgetWindow() {
    m_window = nullptr;
    m_globalCommands.clear();
}

void ShortcutProjection::forgetGrid() {
    m_gridProjections.clear();
}

void ShortcutProjection::forgetDocument() {
    m_documentProjections.clear();
    m_inspectProjections.clear(); // both claim sets die with the surface
}

// A disabled inspect binding still owns its token. Always disarm the
// previous layer before enabling any claims on the new one.
void ShortcutProjection::applyAvailability(bool inspectMode) {
    for(const auto &claim : std::as_const(m_gridProjections))
        claim.shortcut->setEnabled(m_enabled(claim.action));

    QSet<QString> inspectTokens;
    for(const auto &claim : std::as_const(m_inspectProjections)) {
        if(inspectMode)
            inspectTokens.insert(claim.token);
        else
            claim.shortcut->setEnabled(false);
    }
    for(const auto &claim : std::as_const(m_documentProjections))
        claim.shortcut->setEnabled(!inspectTokens.contains(claim.token) && m_enabled(claim.action));
    if(inspectMode) {
        for(const auto &claim : std::as_const(m_inspectProjections))
            claim.shortcut->setEnabled(m_enabled(claim.action));
    }
}
