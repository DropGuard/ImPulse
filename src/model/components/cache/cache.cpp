#include "cache.h"
#include "sourcecontainers/image.h"

struct CachePin final {};

struct Cache::Entry {
    std::shared_ptr<Image> image;
    std::weak_ptr<const CachePin> pin;
};

Cache::Cache() = default;
Cache::~Cache() = default;

bool Cache::contains(const QString &path) const {
    return m_items.contains(path);
}

bool Cache::insert(std::shared_ptr<Image> img) {
    if(!img || m_items.contains(img->filePath()))
        return false;
    m_items.insert(img->filePath(), Entry{img, {}});
    return true;
}

void Cache::remove(const QString &path) {
    const auto it = m_items.find(path);
    if(it != m_items.end() && it->pin.expired())
        m_items.erase(it);
}

void Cache::clear() {
    // A scaler may need this same event loop before releasing its lease.
    trimTo({});
}

std::shared_ptr<Image> Cache::get(const QString &path) const {
    const auto it = m_items.constFind(path);
    return it == m_items.cend() ? nullptr : it->image;
}

CacheLease Cache::lease(const QString &path) {
    const auto it = m_items.find(path);
    if(it == m_items.end())
        return {};
    auto pin = it->pin.lock();
    if(!pin) {
        pin = std::make_shared<const CachePin>();
        it->pin = pin;
    }
    return pin;
}

void Cache::trimTo(const QStringList &pathList) {
    for(auto it = m_items.begin(); it != m_items.end();) {
        if(it->pin.expired() && !pathList.contains(it.key()))
            it = m_items.erase(it);
        else
            ++it;
    }
}

const QList<QString> Cache::keys() const {
    return m_items.keys();
}
