#include "shortcutprojection.h"

#include "actionmanager.h"

#include <QAction>
#include <QKeySequence>
#include <QObject>
#include <QShortcut>
#include <QWidget>

bool isPointerToken(const QString &sequence) {
    auto token = QStringView(sequence).mid(sequence.lastIndexOf(QLatin1Char('+')) + 1);
    if(token == QLatin1String("WheelUp") || token == QLatin1String("WheelDown"))
        return true;
    constexpr auto doubleClick = QLatin1String("_DoubleClick");
    if(token.endsWith(doubleClick))
        token.chop(doubleClick.size());
    return token == QLatin1String("LMB") || token == QLatin1String("RMB") || token == QLatin1String("MiddleButton") ||
           token == QLatin1String("XButton1") || token == QLatin1String("XButton2");
}

ShortcutProjection::ShortcutProjection(QObject *context, std::function<void(const QString &)> invoke)
    : m_context(context), m_invoke(std::move(invoke)) {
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
        projected[it.value()].append(ActionManager::sequencesForToken(it.key()));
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

void ShortcutProjection::rebuildGrid(QWidget *surface, const QMap<QString, QString> &gridTable) {
    qDeleteAll(m_gridProjections);
    m_gridProjections.clear();
    if(!surface)
        return;
    for(auto it = gridTable.constBegin(); it != gridTable.constEnd(); ++it) {
        if(isPointerToken(it.key()))
            continue; // pointer tokens never ride QShortcutMap
        const QList<QKeySequence> seqs = ActionManager::sequencesForToken(it.key());
        for(const QKeySequence &seq : seqs) {
            auto *sc = new QShortcut(seq, surface);
            sc->setContext(Qt::WidgetWithChildrenShortcut);
            const QString actionName = it.value();
            QObject::connect(sc, &QShortcut::activated, m_context, [this, actionName]() {
                m_invoke(actionName);
            });
            m_gridProjections.append(sc);
        }
    }
}

// The document view's set, plus the inspect layer's own claims. The inspect
// layer does not sit ABOVE this table, it is a variant OF it: fit original /
// free zoom says "I am inspecting this image", and the arrows pan the canvas
// instead of changing images. That is the same view in a different mode.
//
// The two claim sets are built side by side but stay separate lists, because
// the way they hand over changed: arming is now an enabled-bit flip
// (applyInspect), not a rebuild. A rebuild per fit-mode change was deleting
// and recreating the whole document projection to express what is one boolean
// of routing.
void ShortcutProjection::rebuildDocument(QWidget *surface, const QMap<QString, QString> &documentTable,
                                         const QMap<QString, QString> &inspectTable, bool inspectMode) {
    for(const SurfaceClaim &claim : std::as_const(m_documentProjections))
        delete claim.shortcut;
    m_documentProjections.clear();
    for(const SurfaceClaim &claim : std::as_const(m_inspectProjections))
        delete claim.shortcut;
    m_inspectProjections.clear();
    if(!surface)
        return;

    const auto addClaims = [&](const QMap<QString, QString> &table, QList<SurfaceClaim> &claims) {
        for(auto it = table.constBegin(); it != table.constEnd(); ++it) {
            if(isPointerToken(it.key()))
                continue; // pointer tokens never ride QShortcutMap
            const QList<QKeySequence> seqs = ActionManager::sequencesForToken(it.key());
            for(const QKeySequence &seq : seqs) {
                auto *sc = new QShortcut(seq, surface);
                sc->setContext(Qt::WidgetWithChildrenShortcut);
                sc->setEnabled(false); // applyInspect decides; arming is deferred to it
                const QString actionName = it.value();
                QObject::connect(sc, &QShortcut::activated, m_context, [this, actionName]() {
                    m_invoke(actionName);
                });
                claims.append({sc, it.key()});
            }
        }
    };
    addClaims(documentTable, m_documentProjections);
    addClaims(inspectTable, m_inspectProjections);
    // the bits are set once, here, so the projection and inspectMode agree the
    // moment the objects exist — no window where both sets or neither is live
    applyInspect(inspectMode);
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

// Tokens are canonical on entry. Disable the previous owner before enabling
// its replacement, and keep unclaimed document shortcuts active.
void ShortcutProjection::applyInspect(bool inspectMode) {
    QSet<QString> inspectTokens;
    for(const SurfaceClaim &claim : std::as_const(m_inspectProjections))
        inspectTokens.insert(claim.token);

    if(inspectMode) {
        // A rebuild can start in inspect mode with every shortcut disabled.
        // Explicitly enable the document keys that inspection leaves alone.
        for(const SurfaceClaim &claim : std::as_const(m_documentProjections))
            claim.shortcut->setEnabled(!inspectTokens.contains(claim.token));
        for(const SurfaceClaim &claim : std::as_const(m_inspectProjections))
            claim.shortcut->setEnabled(true);
    } else {
        // disarm first, then hand the document's own claims back
        for(const SurfaceClaim &claim : std::as_const(m_inspectProjections))
            claim.shortcut->setEnabled(false);
        for(const SurfaceClaim &claim : std::as_const(m_documentProjections))
            claim.shortcut->setEnabled(true);
    }
}
