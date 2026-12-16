#include "directorypresenter.h"

#include "utils/directorytrace.h"

#include <QHash>
#include <QScopeGuard>
#include <QSet>
#include <utility>

DirectoryPresenter::DirectoryPresenter(Thumbnailer &_thumbnailer, QObject *parent)
    : QObject(parent), m_thumbnailer(_thumbnailer), m_showDirs(false) {
    connect(&m_thumbnailer, &Thumbnailer::thumbnailReady, this, &DirectoryPresenter::onThumbnailReady);
}

void DirectoryPresenter::setView(IDirectoryView *newView) {
    if(m_view)
        return;
    m_view = newView;
    populateView();
}

void DirectoryPresenter::unsetModel() {
    if(m_model)
        disconnect(&m_model->listing(), &DirectoryManager::listingChanged, this, &DirectoryPresenter::syncRows);
    m_rows.clear();
    m_model = nullptr;
    // also empty view?
}

void DirectoryPresenter::setModel(std::shared_ptr<DirectoryModel> newModel) {
    if(m_model)
        unsetModel();
    if(!newModel)
        return;
    m_model = newModel;
    populateView();

    connect(&m_model->listing(), &DirectoryManager::listingChanged, this, &DirectoryPresenter::syncRows);
}

void DirectoryPresenter::populateView() {
    m_rows.clear();
    syncRows();
}

void DirectoryPresenter::disconnectView() {
    if(!m_view)
        return;
    // the QPointer is the liveness test: a destroyed widget has already had
    // Qt drop its connections, and a null sender passed to disconnect()
    // would mean "every sender to this receiver" — the model wiring included
    // — so the severing happens only while the widget is alive.
    if(m_viewSender)
        QObject::disconnect(m_viewSender, nullptr, this, nullptr);
    m_rows.clear();
    m_viewSender = nullptr;
    m_view = nullptr;
}

//------------------------------------------------------------------------------

bool DirectoryPresenter::isDirRow(int row) const {
    return m_showDirs && m_model && row >= 0 && row < static_cast<int>(m_model->listing().dirCount());
}

int DirectoryPresenter::rowToFileIndex(int row) const {
    return row - (m_showDirs ? static_cast<int>(m_model->listing().dirCount()) : 0);
}

int DirectoryPresenter::fileRow(int fileIndex) const {
    return m_showDirs ? static_cast<int>(m_model->listing().dirCount()) + fileIndex : fileIndex;
}

QString DirectoryPresenter::pathAtRow(int row) const {
    return isDirRow(row) ? m_model->listing().dirPathAt(row) : m_model->listing().filePathAt(rowToFileIndex(row));
}

int DirectoryPresenter::rowOfPath(const QString &path) const {
    if(!m_model)
        return -1;
    if(m_showDirs && m_model->listing().containsDir(path))
        return m_model->listing().indexOfDir(path);
    if(m_model->listing().containsFile(path))
        return fileRow(m_model->listing().indexOfFile(path));
    return -1;
}

void DirectoryPresenter::syncRows() {
    if(!m_model || !m_viewSender)
        return;
    const auto &listing = m_model->listing();
    auto timer = DirectoryTrace::timer();
    QHash<quint64, int> previous;
    QSet<QString> previousPaths;
    previous.reserve(m_rows.size());
    previousPaths.reserve(m_rows.size());
    for(int index = 0; index < m_rows.size(); ++index) {
        const auto &row = m_rows[index];
        previous.insert(row.id, index);
        previousPaths.insert(row.path);
    }
    QList<ViewEntry> next;
    QList<DirectoryViewRow> plan;
    const int dirs = m_showDirs ? int(listing.dirCount()) : 0;
    const int count = dirs + int(listing.fileCount());
    next.reserve(count);
    plan.reserve(count);
    for(int index = 0; index < count; ++index) {
        const auto &entry = isDirRow(index) ? listing.dirEntryAt(index) : listing.fileEntryAt(rowToFileIndex(index));
        const int oldIndex = previous.value(entry.id, -1);
        DirectoryViewRow row;
        row.previousIndex = oldIndex;
        if(oldIndex >= 0) {
            const auto &old = m_rows[oldIndex];
            if(old.name != entry.name)
                row.newName = entry.name;
            row.contentChanged = old.contentRevision != entry.contentRevision;
        } else {
            row.contentChanged = !entry.isDirectory && previousPaths.contains(entry.path);
        }
        plan.append(std::move(row));
        next.append(ViewEntry{entry.id, entry.name, entry.path, entry.contentRevision});
    }
    const bool firstRows = m_rows.isEmpty() && !next.isEmpty();
    m_rows = std::move(next);
    const qint64 planMs = timer.isValid() ? timer.restart() : 0;
    m_view->applyRows(plan);
    if(firstRows)
        selectAndFocus(0);
    if(timer.isValid() && m_viewSender)
        qDebug() << "[dir-trace] rows session" << listing.appliedSession() << "rev" << listing.appliedRevision()
                 << m_viewSender->metaObject()->className() << "count" << count << "plan-ms" << planMs << "view-ms"
                 << timer.elapsed();
}

bool DirectoryPresenter::showDirs() {
    return m_showDirs;
}

void DirectoryPresenter::setShowDirs(bool mode) {
    if(mode == m_showDirs)
        return;
    m_showDirs = mode;
    syncRows();
}

QList<QString> DirectoryPresenter::selectedPaths() const {
    QList<QString> paths;
    if(!m_view)
        return paths;
    // const local: iterating a by-value temporary directly would detach it
    const QList<int> selection = m_view->selectedRows();
    for(const int i : selection)
        paths << pathAtRow(i);
    return paths;
}

void DirectoryPresenter::generateThumbnails(const QList<int> &indexes, int size, bool crop, bool force) {
    if(!m_view || !m_model)
        return;
    const auto timer = DirectoryTrace::timer();
    m_thumbnailer.clearTasks();
    const auto batch = m_thumbnailer.batch();
    const auto logBatch = qScopeGuard([&] {
        if(timer.isValid() && m_viewSender && m_model)
            qDebug() << "[dir-trace] thumbnail batch" << batch << "session" << m_model->listing().appliedSession()
                     << m_viewSender->metaObject()->className() << "rows" << indexes.size() << "dispatch-ms"
                     << timer.elapsed();
    });
    if(!m_showDirs) {
        for(int i : indexes)
            m_thumbnailer.getThumbnailAsync(m_model->listing().filePathAt(i), size, crop, force);
        return;
    }
    const QColor iconColor = settings->colorScheme().icons;
    for(int i : indexes) {
        if(isDirRow(i)) {
            if(!m_directoryIcon || m_directoryIconSize != size || m_directoryIconColor != iconColor) {
                QSvgRenderer svgRenderer;
                svgRenderer.load(QString(":/res/icons/common/other/folder32-scalable.svg"));
                int factor = (size * 0.90f) / svgRenderer.defaultSize().width();
                auto image = std::make_shared<QImage>(svgRenderer.defaultSize() * factor, QImage::Format_ARGB32);
                image->fill(Qt::transparent);
                QPainter pixPainter(image.get());
                svgRenderer.render(&pixPainter);
                pixPainter.end();
                ImageLib::recolor(*image, iconColor);
                m_directoryIcon = std::move(image);
                m_directoryIconSize = size;
                m_directoryIconColor = iconColor;
            }
            auto thumb = std::make_shared<Thumbnail>(m_model->listing().dirNameAt(i), "Folder", size, m_directoryIcon);
            m_view->setThumbnail(i, thumb);
        } else {
            m_thumbnailer.getThumbnailAsync(m_model->listing().filePathAt(rowToFileIndex(i)), size, crop, force);
        }
    }
}

void DirectoryPresenter::onThumbnailReady(std::shared_ptr<Thumbnail> thumb, const QString &filePath) {
    if(!m_view || !m_model)
        return;
    int index = m_model->listing().indexOfFile(filePath);
    if(index == -1)
        return;
    m_view->setThumbnail(fileRow(index), thumb);
}

void DirectoryPresenter::onItemActivated(int absoluteIndex) {
    if(!m_model)
        return;
    if(isDirRow(absoluteIndex))
        emit dirActivated(m_model->listing().dirPathAt(absoluteIndex));
    else
        emit fileActivated(m_model->listing().filePathAt(rowToFileIndex(absoluteIndex)));
}

QString DirectoryPresenter::currentPath() const {
    if(!m_view || !m_model)
        return {};
    const int row = m_view->currentRow();
    if(row < 0 || !m_view->selectedRows().contains(row))
        return {};
    return pathAtRow(row);
}

void DirectoryPresenter::onDraggedOut() {
    emit draggedOut(selectedPaths());
}

void DirectoryPresenter::onDraggedOver(int index) {
    if(!m_model || m_view->selectedRows().contains(index))
        return;
    if(isDirRow(index))
        m_view->setDragHover(index);
}

void DirectoryPresenter::onDroppedInto(const QMimeData *data, QObject *source, int targetIndex) {
    if(!data->hasUrls())
        return;

    // ignore drops into selected / current folder when we are the source of dropEvent
    if(source && (m_view->selectedRows().contains(targetIndex) || targetIndex == -1))
        return;
    // ignore drops into a file
    // todo: drop into a current dir when target is a file
    if(m_showDirs && !isDirRow(targetIndex))
        return;

    // convert urls to qstrings
    QStringList pathList;
    QList<QUrl> urlList = data->urls();
    for(int i = 0; i < urlList.size(); ++i)
        pathList.append(urlList.at(i).toLocalFile());

    // get target dir path
    QString destDir;
    if(isDirRow(targetIndex))
        destDir = m_model->listing().dirPathAt(targetIndex);
    if(destDir.isEmpty()) // fallback to the current dir
        destDir = m_model->listing().directoryPath();
    pathList.removeAll(destDir); // remove target dir from source list

    // pass to core
    emit droppedInto(pathList, destDir);
}

void DirectoryPresenter::selectAndFocus(const QString &path) {
    if(!m_model || !m_view || path.isEmpty())
        return;
    const int row = rowOfPath(path);
    if(row != -1) {
        m_view->select(row);
        m_view->focusOn(row);
    }
}

void DirectoryPresenter::selectAndFocus(int absoluteIndex) {
    if(!m_model || !m_view)
        return;
    m_view->select(absoluteIndex);
    m_view->focusOn(absoluteIndex);
}
