#include "cache.h"

Cache::Cache() {
}

// the map owns its items raw: without this, every entry alive at destruction
// leaks (caught by LSan on the first sanitizer run)
Cache::~Cache() {
    qDeleteAll(m_items);
}

bool Cache::contains(const QString &path) const {
    return m_items.contains(path);
}

bool Cache::insert(std::shared_ptr<Image> img) {
    if(!img)
        return false; // reporting success for a failed decode hides the failure
    if(m_items.contains(img->filePath()))
        return false;
    m_items.insert(img->filePath(), new CacheItem(img));
    return true;
}

void Cache::remove(const QString &path) {
    if(m_items.contains(path) && !m_items[path]->pinned()) {
        auto *item = m_items.take(path);
        delete item;
    }
}

void Cache::clear() {
    // Eviction never waits for a lease: its owner may need this same event
    // loop to finish scaling. A later trim/clear removes released entries.
    for(auto it = m_items.begin(); it != m_items.end();) {
        if(it.value()->pinned()) {
            ++it;
            continue;
        }
        delete it.value();
        it = m_items.erase(it);
    }
}

std::shared_ptr<Image> Cache::get(const QString &path) const {
    if(m_items.contains(path)) {
        CacheItem *item = m_items.value(path);
        return item->getContents();
    }
    return nullptr;
}

CacheLease Cache::lease(const QString &path) {
    const auto item = m_items.value(path, nullptr);
    return item ? item->lease() : CacheLease{};
}

// removes all items except the ones in list
void Cache::trimTo(const QStringList &pathList) {
    for(auto it = m_items.begin(); it != m_items.end();) {
        // keep what the caller listed, keep what is in use, evict the rest now
        if(!pathList.contains(it.key()) && !it.value()->pinned()) {
            delete it.value();
            it = m_items.erase(it);
        } else {
            ++it;
        }
    }
}

const QList<QString> Cache::keys() const {
    return m_items.keys();
}
