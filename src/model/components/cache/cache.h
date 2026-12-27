#pragma once

#include <QMap>
#include <QStringList>
#include <memory>

class Image;

// Copies share one eviction pin. Its destruction never needs the cache.
struct CachePin;
using CacheLease = std::shared_ptr<const CachePin>;

class Cache {
  public:
    Cache();
    ~Cache();
    Cache(const Cache &) = delete;
    Cache &operator=(const Cache &) = delete;
    bool contains(const QString &path) const;
    void remove(const QString &path);
    void clear();

    bool insert(std::shared_ptr<Image> img);
    void trimTo(const QStringList &list);

    std::shared_ptr<Image> get(const QString &path) const;
    // Called on the cache owner thread; copies share one eviction pin.
    CacheLease lease(const QString &path);
    // test-only: the cache's contents as keys, so a suite can assert what a
    // duplicate insert or a trim actually stored. Production reads through get.
    const QList<QString> keys() const;

  private:
    struct Entry;
    QMap<QString, Entry> m_items;
};
