#pragma once

// Transient surfaces, extracted from MW (the strangler rewrite of
// mainwindow.cpp): the floating message, the copy/move overlay, the save
// confirmation overlay, the rename overlay, the image info overlay, and the
// controls overlay, plus the lazy setup dance each of them used to get in MW.
// Domain requests the overlays emit are re-emitted here; Core connects to
// this host directly.

#include <QObject>
#include <memory>

#include "gui/ioverlayhost.h"
#include "gui/ipendingsurface.h"

class FloatingMessageProxy;
class ImageInfoOverlayProxy;
class MW;
class ViewerWidget;
class DocumentWidget;
class CopyOverlay;
class SaveConfirmOverlay;
class RenameOverlay;
class ControlsOverlay;

class OverlayHost : public IOverlayHost {
    Q_OBJECT
  public:
    explicit OverlayHost(MW *container, ViewerWidget *viewer, DocumentWidget *docWidget);
    ~OverlayHost() override;

    void triggerCopyOverlay() override;
    void triggerMoveOverlay() override;
    void showSaveOverlay() override;
    void hideSaveOverlay() override;
    void setSaving(bool saving) override;
    void toggleRenameOverlay(const QString &currentName) override;
    void toggleImageInfoOverlay() override;
    void setExifInfo(const QMap<QString, QString> &exifInfo) override;
    void showMessageDirectory(const QString &dirName) override;
    void showMessage(const QString &text, int duration = 1500) override;
    void showMessageSuccess(const QString &text) override;
    void showWarning(const QString &text) override;
    void showError(const QString &text) override;
    // settings-driven visibility of the fullscreen controls overlay
    void updateControlsOverlay();
    void hideControlsOverlay();
    // view switches hide every transient surface
    void hideTransientOverlays();
    // the pending-work lock's condition: any registered surface holding
    // unfinished work
    bool hasPendingSurface() const override;
    // the projection re-derives the rename target on every state write
    void setRenameOverlayName(const QString &name);
    void saveCopySettings();

  private:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void setupCopyOverlay();
    void setupSaveOverlay();
    void updateSaveOverlay();
    void setupRenameOverlay();

    MW *m_container;
    ViewerWidget *m_viewer;
    DocumentWidget *m_docWidget;
    // non-QObject proxies: this host is their owner
    std::unique_ptr<FloatingMessageProxy> m_floatingMessage;
    std::unique_ptr<ImageInfoOverlayProxy> m_imageInfoOverlay;
    // QObject widgets: the parent tree owns them, these pointers observe
    CopyOverlay *m_copyOverlay = nullptr;
    SaveConfirmOverlay *m_saveOverlay = nullptr;
    bool m_saveOverlayRequested = false;
    bool m_saving = false;

    // the pending-surface registry: blocking by birth (every setup registers),
    // passive surfaces opt out by simply not joining. The lock's condition is
    // this registry, never a checklist at the gate.
    QList<IPendingSurface *> m_pendingSurfaces;
    RenameOverlay *m_renameOverlay = nullptr;
    ControlsOverlay *m_controlsOverlay = nullptr;
};
