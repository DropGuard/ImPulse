#pragma once

#include "sourcecontainers/image.h"
#include <memory>

// Copies share one pin. Its destruction touches neither Cache nor CacheItem,
// so releasing the final copy is safe even after the cache has been destroyed.
struct CachePin final {};
using CacheLease = std::shared_ptr<const CachePin>;

class CacheItem {
  public:
    CacheItem() = default;
    explicit CacheItem(std::shared_ptr<Image> contents);
    std::shared_ptr<Image> getContents();
    CacheLease lease();
    bool pinned() const;

  private:
    std::shared_ptr<Image> m_contents;
    std::weak_ptr<const CachePin> m_pin;
};
