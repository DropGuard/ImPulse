#pragma once
#include <condition_variable>
#include <mutex>

#ifdef __clang__
#define POOL_CAPABILITY(name) __attribute__((capability(name)))
#define POOL_SCOPED __attribute__((scoped_lockable))
#define POOL_ACQUIRE(...) __attribute__((acquire_capability(__VA_ARGS__)))
#define POOL_RELEASE(...) __attribute__((release_capability(__VA_ARGS__)))
#define POOL_REQUIRES(...) __attribute__((requires_capability(__VA_ARGS__)))
#define POOL_GUARDED_BY(lock) __attribute__((guarded_by(lock)))
#else
#define POOL_CAPABILITY(name)
#define POOL_SCOPED
#define POOL_ACQUIRE(...)
#define POOL_RELEASE(...)
#define POOL_REQUIRES(...)
#define POOL_GUARDED_BY(lock)
#endif

// Local to the WorkerPool pilot. std::mutex/standard guards in libstdc++ do
// not expose Clang capabilities. This adapter preserves their runtime locking.
class POOL_CAPABILITY("mutex") PoolMutex {
  public:
    void lock() POOL_ACQUIRE() {
        m_mutex.lock();
    }
    void unlock() POOL_RELEASE() {
        m_mutex.unlock();
    }

  private:
    std::mutex m_mutex;
};

class POOL_SCOPED POOL_CAPABILITY("mutex") PoolLock {
  public:
    explicit PoolLock(PoolMutex &mutex) POOL_ACQUIRE(mutex) : m_lock(mutex) {
    }
    ~PoolLock() POOL_RELEASE() = default;
    void lock() POOL_ACQUIRE() {
        m_lock.lock();
    }
    void unlock() POOL_RELEASE() {
        m_lock.unlock();
    }
    // A wait temporarily releases and reacquires the same mutex. No caller
    // state may be inspected without rechecking its predicate after wakeup.
    // std's wait implementation is opaque to capability analysis; the caller
    // retains the capability on return, exactly as condition_variable promises.
    void wait(std::condition_variable_any &condition) POOL_REQUIRES(this) {
        condition.wait(m_lock);
    }

  private:
    std::unique_lock<PoolMutex> m_lock;
};
