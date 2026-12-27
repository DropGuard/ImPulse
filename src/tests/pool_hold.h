#pragma once

#include <QSemaphore>
#include <chrono>
#include <future>
#include <memory>
#include <utility>
#include "components/workerpool/workerpool.h"

namespace testpool {

// Declare after the object using the pool so early failures release the worker first.
class PoolHold {
  public:
    explicit PoolHold(WorkerPool &pool) {
        pool.submit(PoolOwner::Maintenance, 100, std::make_unique<HoldJob>(m_gate));
    }
    ~PoolHold() {
        release();
    }
    bool started() const {
        return m_started.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    // Use inside callbacks that must keep queued GUI deliveries pending.
    bool waitUntilStarted() const {
        return m_started.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    }
    void release() {
        m_gate->resume.release();
    }

  private:
    struct Gate {
        std::promise<void> started;
        QSemaphore resume;
    };
    class HoldJob final : public PoolJob {
      public:
        explicit HoldJob(std::shared_ptr<Gate> gate) : m_gate(std::move(gate)) {
        }
        void run() override {
            m_gate->started.set_value();
            m_gate->resume.acquire();
        }

      private:
        std::shared_ptr<Gate> m_gate;
    };
    std::shared_ptr<Gate> m_gate = std::make_shared<Gate>();
    std::future<void> m_started = m_gate->started.get_future();
};

} // namespace testpool
