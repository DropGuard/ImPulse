#include "shortcutprojection.h"

#include "actionmanager.h"

#include <QAction>
#include <QKeySequence>
#include <QObject>
#include <QShortcut>
#include <QWidget>

bool isPointerToken(const QString &token) {
    return token == QStringLiteral("WheelUp") || token == QStringLiteral("WheelDown") ||
           token == QStringLiteral("LMB") || token == QStringLiteral("RMB") ||
           token == QStringLiteral("MiddleButton") || token == QStringLiteral("XButton1") ||
           token == QStringLiteral("XButton2") || token.endsWith(QStringLiteral("_DoubleClick"));
}

ShortcutProjection::ShortcutProjection(QObject *context, std::function<void(const QString &)> invoke)
    : m_context(context), m_invoke(std::move(invoke)) {
}

ShortcutProjection::~ShortcutProjection() = default;

// The global table's projection onto the registered QActions. What is left
// here is small on purpose: the keyboard's view-specific keys are not in this
// table at all any more, they ride the document surface's and the grid's own
// QShortcuts. So there is nothing to de-claim — a key belongs to exactly one
// surface by construction, and Qt's context rules do the rest.
void ShortcutProjection::reproject(const QMap<QString, QString> &globalTable, const QMap<QString, QAction *> &actions) {
    QMap<QString, QList<QKeySequence>> projected;
    for(auto it = globalTable.constBegin(); it != globalTable.constEnd(); ++it) {
        if(isPointerToken(it.key()))
            continue; // pointer tokens never ride QShortcutMap
        projected[it.value()].append(ActionManager::sequencesForToken(it.key()));
    }
    for(auto it = actions.constBegin(); it != actions.constEnd(); ++it)
        it.value()->setShortcuts(projected.value(it.key()));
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

void ShortcutProjection::forgetGrid() {
    m_gridProjections.clear();
}

void ShortcutProjection::forgetDocument() {
    m_documentProjections.clear();
    m_inspectProjections.clear(); // both claim sets die with the surface
}

// Arming and disarming, without touching an object: the inspect claims and the
// document claims they shadow are both already built; only their enabled bits
// move. The law is per TOKEN, not per set, because users can bind any token
// into either table — "disable all of document while inspect is armed" would
// silently take away document keys that inspect does not claim (every
// non-arrow key). Token comparison, not sequence comparison: two tables can
// spell the same physical key differently and still collide.
//
// Order matters for exactly one reason: turn OFF before turning ON, so no key
// is ever live twice, not even between two statements.
void ShortcutProjection::applyInspect(bool inspectMode) {
    QSet<QString> inspectTokens;
    for(const SurfaceClaim &claim : std::as_const(m_inspectProjections))
        inspectTokens.insert(claim.token);

    if(inspectMode) {
        // document first: give up every claim the inspect layer is about to take
        for(const SurfaceClaim &claim : std::as_const(m_documentProjections)) {
            if(inspectTokens.contains(claim.token))
                claim.shortcut->setEnabled(false);
        }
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
