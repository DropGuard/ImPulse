#pragma once

// Shared fakes for suites that construct Core without a window.

#include <memory>

#include "core.h"
#include "core_test_helpers.h"

class HeadlessCore {
  protected:
    // Component-only cases can leave Core unconstructed.
    Core &core() {
        if(!m_core)
            m_core = std::make_unique<Core>(headlessDeps());
        return *m_core;
    }

    Core::Deps headlessDeps(WorkerPool *pool = nullptr) {
        Core::Deps deps;
        deps.headless = true;
        deps.pool = pool;
        deps.ui = &m_ui;
        deps.overlays = &m_overlays;
        deps.view = &m_view;
        return deps;
    }

    coretest::FakeInteractions m_ui;
    coretest::FakeOverlayHost m_overlays;
    coretest::RecordingView m_view;
    std::unique_ptr<Core> m_core;
};
