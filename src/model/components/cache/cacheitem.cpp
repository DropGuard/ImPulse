#include "cacheitem.h"

CacheItem::CacheItem(std::shared_ptr<Image> contents) : m_contents(std::move(contents)) {
}

std::shared_ptr<Image> CacheItem::getContents() {
    return m_contents;
}

CacheLease CacheItem::lease() {
    auto pin = m_pin.lock();
    if(!pin) {
        pin = std::make_shared<const CachePin>();
        m_pin = pin;
    }
    return pin;
}

bool CacheItem::pinned() const {
    return !m_pin.expired();
}
