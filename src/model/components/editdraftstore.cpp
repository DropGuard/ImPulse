#include "editdraftstore.h"

#include "components/workerpool/workerpool.h"

#include <QDir>
#include <QStandardPaths>
#include <utility>

namespace {
QString draftDirectory() {
    const QString override = qEnvironmentVariable("QIMGV_DRAFT_DIR");
    if(!override.isEmpty())
        return QFileInfo(override).absoluteFilePath();
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("edit-drafts"));
}
} // namespace

class EditDraftStore::Writer : public PoolJob {
  public:
    explicit Writer(EditDraftStore &store) : m_store(store) {
    }
    ~Writer() override {
        std::lock_guard lock(m_store.m_mutex);
        --m_store.m_writers;
        m_store.m_idle.notify_all();
    }
    void run() override {
        m_store.drain();
    }

  private:
    EditDraftStore &m_store;
};

EditDraftStore::EditDraftStore(WorkerPool &pool) : EditDraftStore(pool, draftDirectory()) {
}

EditDraftStore::EditDraftStore(WorkerPool &pool, QString directory) : m_pool(pool), m_storage(std::move(directory)) {
}

EditDraftStore::~EditDraftStore() {
    flush();
}

QString EditDraftStore::pathOf(const QUuid &id) const {
    return m_storage.pathOf(id);
}

void EditDraftStore::write(const QUuid &id, const QString &sourcePath, std::shared_ptr<const QImage> pixels) {
    enqueue(id, {sourcePath, std::move(pixels)});
}

void EditDraftStore::remove(const QUuid &id) {
    enqueue(id, {});
}

void EditDraftStore::enqueue(const QUuid &id, Change change) {
    std::lock_guard lock(m_mutex);
    m_pending.insert(id, std::move(change));
    if(!m_writing) {
        m_writing = true;
        ++m_writers;
        m_pool.submit(PoolOwner::EditDrafts, 0, std::make_unique<Writer>(*this));
    }
}

void EditDraftStore::drain() {
    for(;;) {
        QUuid id;
        Change change;
        {
            std::lock_guard lock(m_mutex);
            if(m_pending.isEmpty()) {
                m_writing = false;
                return;
            }
            auto next = m_pending.begin();
            id = next.key();
            change = std::move(next.value());
            m_pending.erase(next);
        }
        const bool success =
            change.pixels ? m_storage.write(id, change.sourcePath, *change.pixels) : m_storage.remove(id);
        {
            std::lock_guard lock(m_mutex);
            if(success)
                m_failed.remove(id);
            else
                m_failed.insert(id);
        }
        if(!success)
            QMetaObject::invokeMethod(this, &EditDraftStore::writeFailed, Qt::QueuedConnection);
    }
}

bool EditDraftStore::flush() {
    std::unique_lock lock(m_mutex);
    m_idle.wait(lock, [this] {
        return m_writers == 0;
    });
    return m_failed.isEmpty();
}

QList<RecoverableEdit> EditDraftStore::recoverable() const {
    return m_storage.list();
}

QImage EditDraftStore::read(const QUuid &id) const {
    return m_storage.read(id);
}
