#pragma once

#include <QThread>
#include <atomic>
#include <memory>
#include <utility>
#include "components/workerpool/workerpool.h"

namespace testpool {

// Declare after the object using the pool: even an early assertion failure
// releases the worker before that object's destructor waits for its jobs.
class PoolHold {
  public:
    explicit PoolHold(WorkerPool &pool) {
        pool.submit(PoolOwner::Maintenance, 100, std::make_unique<HoldJob>(m_gate, m_started));
    }
    ~PoolHold() {
        release();
    }
    bool started() const {
        return m_started->load();
    }
    void release() {
        m_gate->store(true);
    }

  private:
    class HoldJob : public PoolJob {
      public:
        HoldJob(std::shared_ptr<std::atomic_bool> gate, std::shared_ptr<std::atomic_bool> started)
            : m_gate(std::move(gate)), m_started(std::move(started)) {
        }
        void run() override {
            m_started->store(true);
            while(!m_gate->load())
                QThread::msleep(1);
        }

      private:
        std::shared_ptr<std::atomic_bool> m_gate;
        std::shared_ptr<std::atomic_bool> m_started;
    };
    std::shared_ptr<std::atomic_bool> m_gate = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::atomic_bool> m_started = std::make_shared<std::atomic_bool>(false);
};

} // namespace testpool
