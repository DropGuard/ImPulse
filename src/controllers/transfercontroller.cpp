/*
 * Core's clipboard and drag-and-drop, as an object: the app as a mime source
 * and sink — clipboard writes, drop-ins, drag-outs, the folder view's paste
 * and the mime payload builders. It reads the
 * selection and the model, opens through NavigationController, places files
 * through FileOpsController, and speaks through the overlay and dialog seams.
 * The listing materializes on first load, so the model arrives via
 * attachModel.
 *
 * A QObject because a drag out carries this object as its source:
 * onDropIn's self-drop check compares against the same object that started
 * the drag. The application parents the drag so a pending platform transfer
 * can retain its MIME data after this controller disappears.
 */

#include "transfercontroller.h"
#include "utils/pngoutput.h"
#include <utility>

#include "navigationcontroller.h"
#include "fileopscontroller.h"
#include "components/directorymodel.h"
#include "gui/ioverlayhost.h"
#include "gui/dialoghost.h"
#include "settings.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QDrag>
#include <QFileInfo>
#include <QMimeData>
#include <QPointer>
#include <QUrl>

import impulse.files;
import impulse.selection;

namespace {
class ImageMimeData final : public QMimeData {
  public:
    explicit ImageMimeData(ImageExportJob::Artifact artifact) : m_artifact(std::move(artifact)) {
    }

  private:
    // Clipboard replacement and the end of a drag release just their artifact.
    const ImageExportJob::Artifact m_artifact;
};

QMimeData *mimeDataForPixels(QString path, DocumentType type, const std::shared_ptr<const QImage> &pixels,
                             bool clipboard, ImageExportJob::Artifact artifact = {}) {
    if(artifact)
        path = artifact->path();
    auto *mimeData = new ImageMimeData(std::move(artifact));
    // setImageData during a drag hangs Xorg; only the clipboard carries pixels.
    if(clipboard && type != VIDEO && pixels)
        mimeData->setImageData(*pixels);
    mimeData->setUrls({QUrl::fromLocalFile(path)});
    return mimeData;
}
} // namespace

TransferController::TransferController(const SelectionContext &selection, NavigationController &nav,
                                       FileOpsController &fileOps, DialogHost *dialogs, IOverlayHost *overlays,
                                       QObject *parent)
    : QObject(parent), m_selection(selection), m_nav(nav), m_fileOps(fileOps), m_dialogs(dialogs),
      m_overlays(overlays) {
}

void TransferController::attachModel(DirectoryModel *model) {
    cancelPendingCopy();
    m_model = model;
}

void TransferController::setOverlayHost(IOverlayHost *overlays) {
    m_overlays = overlays;
}

void TransferController::cancelPendingCopy() {
    ++m_copyTicket;
}

void TransferController::stopClipboard() {
    m_clipboardStopped = true;
    cancelPendingCopy();
}

// TODO: also copy selection from folder view?
void TransferController::copyFileClipboard() {
    if(m_clipboardStopped)
        return;
    const quint64 ticket = ++m_copyTicket;
    if(m_model->listing().isEmpty())
        return;
    m_model->documents().requestFullPixels(
        Selection::path(m_selection), this, [this, ticket](const DocumentOperations::PixelResult &result) {
            if(ticket != m_copyTicket || result.state == FullPixelsJob::State::Cancelled)
                return;
            if(result.state != FullPixelsJob::State::Ready) {
                m_overlays->showError(tr("Could not open image"));
                return;
            }
            const bool needsExport = result.type == STATIC && result.edited;
            const auto publish = [this, ticket, result, needsExport](ImageExportJob::Artifact artifact) {
                if(ticket != m_copyTicket)
                    return;
                if(needsExport && !artifact) {
                    m_overlays->showError(tr("Could not export image"));
                    return;
                }
                auto *mimeData = mimeDataForPixels(result.path, result.type, result.pixels, true, std::move(artifact));
                const QByteArray gnomeFormat = QByteArray("copy\n").append(QUrl(mimeData->text()).toEncoded());
                mimeData->setData("x-special/gnome-copied-files", gnomeFormat);
                mimeData->setData("application/x-kde-cutselection", "0");
                const QPointer<TransferController> guard(this);
                QApplication::clipboard()->setMimeData(mimeData);
                if(guard && ticket == guard->m_copyTicket)
                    guard->m_overlays->showMessage(tr("File copied"));
            };
            if(needsExport)
                m_model->documents().exportTemporaryPng(result.pixels, settings->tmpDir(), 30, this, publish);
            else
                publish({});
        });
}

void TransferController::copyPathClipboard() {
    if(m_clipboardStopped)
        return;
    cancelPendingCopy();
    const QString path = Selection::entryPath(m_selection, m_model->listing());
    if(path.isEmpty())
        return;
    const quint64 ticket = m_copyTicket;
    const QPointer<TransferController> guard(this);
    QApplication::clipboard()->setText(path);
    if(guard && ticket == guard->m_copyTicket)
        guard->m_overlays->showMessage(tr("Path copied"));
}

// The folder view's Ctrl+V. The clipboard's urls are the files to place; the
// model's directory is where. interactiveCopy is the same path the copy
// overlay uses, so overwrite prompts, error decoding and the watcher's
// refresh are all the ones already exercised — this command adds no file
// machinery of its own, it only answers "which paths, which directory".
//
// Deliberately skipped rather than reported:
//   - a remote url (toLocalFile() is empty) — the same refusal
//     openFromClipboard makes, for the same reason: only local files exist
//     for this application;
//   - a file already in the destination directory — copying a file onto
//     itself is not a user intent, and interactiveCopy would raise an
//     overwrite prompt for an operation that can only produce an identical
//     file.
void TransferController::pasteFilesToCurrentDirectory() {
    const QString destDir = m_model->listing().directoryPath();
    if(destDir.isEmpty())
        return; // no directory to paste into
    const QMimeData *mimeData = QApplication::clipboard()->mimeData();
    if(!mimeData || !mimeData->hasUrls())
        return;
    const auto paths = Selection::pasteSources(mimeData->urls(), destDir);
    if(paths.isEmpty())
        return;
    m_fileOps.interactiveCopy(paths, destDir);
}

void TransferController::openFromClipboard() {
    // A blocked URL must not fall through to exporting clipboard pixels.
    if(!m_nav.allowNavigation())
        return;
    const QPointer<TransferController> guard(this);
    auto *cb = QApplication::clipboard();
    // Reading platform data and opening a URL can reenter the event loop.
    // A replacement clipboard must not supply a different fallback image.
    const QPointer<const QMimeData> mimeData(cb->mimeData());
    if(!guard || !mimeData)
        return;

    // try opening url
    const auto urls = mimeData->urls();
    if(!urls.isEmpty()) {
        const auto &url = urls.constFirst();
        const QString path = url.toLocalFile();
        if(path.isEmpty()) {
            qDebug() << "Could not load url:" << url;
            qDebug() << "Currently only local files are supported.";
        } else if(!guard || m_nav.loadPath(path)) {
            return;
        }
    }

    if(!guard || !m_nav.canNavigate() || !mimeData || !mimeData->hasImage())
        return;
    const QImage image = cb->image();
    if(!guard || !mimeData || image.isNull() || !m_nav.canNavigate())
        return;
    const auto &listing = m_model->listing();
    const QString directory = listing.isEmpty() ? QDir::homePath() : listing.directoryPath();
    const QString destPath = m_dialogs->getSaveFileName(QDir(directory).filePath("clipboard.png"));
    // The modal dialog may have outlived this controller or a new edit.
    if(!guard || destPath.isEmpty() || !m_nav.allowNavigation())
        return;
    if(FileOperations::saveWithBackup(image, destPath, settings->JPEGSaveQuality()))
        m_nav.loadPath(destPath);
}

void TransferController::onDropIn(const QMimeData *mimeData, QObject *source) {
    if(source == this || !mimeData)
        return;
    const QPointer<TransferController> guard(this);
    const QString path = mimeData->urls().value(0).toLocalFile();
    if(guard && !path.isEmpty())
        m_nav.loadPath(path);
}

// drag'n'drop
// drag image out of the program
void TransferController::onDraggedOut() {
    onDraggedOut(Selection::paths(m_selection));
}

QMimeData *TransferController::mimeDataForPaths(const QList<QString> &paths) {
    QMimeData *mimeData;
    // single selection, image
    if(paths.count() == 1 && m_model->listing().containsFile(paths.first())) {
        // a drag carries a URL; only an edit (always held) needs rendering, so
        // what the model holds is enough and an uncached file is just its path
        mimeData = mimeDataForDrag(m_model->cachedImage(paths.last()));
        // the Image object may simply not be in the cache — an entry in the
        // listing is a file whether or not its full-size image was loaded.
        // An empty QMimeData makes every drop target refuse the drag with a
        // forbidden cursor for its entire lifetime.
        if(!mimeData)
            return nullptr;
        if(!mimeData->hasUrls())
            mimeData->setUrls({QUrl::fromLocalFile(paths.first())});
    } else { // multi-selection, or single directory. drag urls
        mimeData = new QMimeData();
        QList<QUrl> urlList;
        for(const auto &path : paths)
            urlList << QUrl::fromLocalFile(path);
        mimeData->setUrls(urlList);
    }
    return mimeData;
}

void TransferController::onDraggedOut(const QList<QString> &paths) {
    if(paths.isEmpty())
        return;
    // Qt owns the drag until the platform finishes transferring its MIME data,
    // which on X11 can outlive exec(). Its payload retains the temporary PNG.
    auto *mimeData = mimeDataForPaths(paths);
    if(!mimeData) {
        m_overlays->showError(tr("Could not export image"));
        return;
    }
    auto *drag = new QDrag(this);
    // Keep this as the source for self-drop detection, but let the platform
    // retain the MIME after the controller dies (XCB may consume it after exec).
    drag->setParent(qApp);
    drag->setMimeData(mimeData);
    // Source destruction inside exec's nested event loop must cancel the
    // gesture without deleting the drag out from under the platform backend.
    const auto cancelOnDestruction = connect(this, &QObject::destroyed, drag, [] {
        QDrag::cancel();
    });
    drag->exec(Qt::CopyAction | Qt::MoveAction | Qt::LinkAction, Qt::CopyAction);
    // exec may have destroyed this controller. Only use the local connection.
    QObject::disconnect(cancelOnDestruction);
}

QMimeData *TransferController::mimeDataForDrag(std::shared_ptr<Image> img) {
    if(!img)
        return new QMimeData();
    // Animated images may decode in getImage(). A drag only needs pixels for
    // a held static draft; everything else is just the original file URL.
    const auto pixels = img->type() == STATIC && img->isEdited() ? img->getImage() : nullptr;
    ImageExportJob::Artifact artifact;
    if(pixels) {
        artifact = PngOutput::temporaryPng(*pixels, settings->tmpDir(), 80);
        if(!artifact)
            return nullptr;
    }
    return mimeDataForPixels(img->filePath(), img->type(), pixels, false, std::move(artifact));
}
