#pragma once

#include <QString>
#include <QStringList>
#include <functional>
#include "gui/dialogs/dialogresult.h"

// The questions the command surface asks the user, abstracted so tests can
// script the answers and drive the interactive state machines (doInteractiveCopy /
// doInteractiveMove and the confirmation-gated slots) without modal dialogs.
// Production implements it on MW (the dialogs belong to the main window);
// tests implement it with a scripted fake.
class IUserInteractions {
  public:
    virtual ~IUserInteractions() = default;

    // yes/no question; false means the caller aborts the gated action
    virtual bool showConfirmation(const QString &title, const QString &msg) = 0;
    // the file-replace question; the DialogResult is consumed with its
    // sticky-batch semantics (see dialogresult.h)
    virtual DialogResult fileReplaceDialog(const QString &src, const QString &dst, FileReplaceMode mode,
                                           bool multiple) = 0;
    // Production returns immediately and replies when its nonmodal question is
    // answered. The default preserves synchronous scripted providers.
    virtual void requestFileReplacement(const QString &source, const QString &target, FileReplaceMode mode,
                                        bool multiple, std::function<void(DialogResult)> reply) {
        reply(fileReplaceDialog(source, target, mode, multiple));
    }
    // Discard a pending question without calling its reply.
    virtual void dismissFileReplacement() {
    }
    virtual void showFileOperationReport(const QString &, const QStringList &) {
    }
    // Non-modal file-operation status: operation is an already translated title,
    // path is the current item, and completed/total count items, not bytes.
    // total == 0 means scanning with indeterminate progress. Cancellation stays
    // visible until hideFileOperationProgress(), and cancel may synchronously hide it.
    // Defaults keep scripted providers that do not display progress compatible.
    virtual void showFileOperationProgress(const QString &, const QString &, int, int, bool, std::function<void()>) {
    }
    virtual void hideFileOperationProgress() {
    }
};
