#pragma once

// The headless-Core fixture body that core_fileops_tests, core_delivery_tests
// and edit_save_tests carried by copy-paste: the three fakes, the lazy core()
// and the Deps wiring them. A mixin, not a gtest fixture — each suite
// inherits its own ::testing::Test (and, where the engine stack is in play,
// EngineStackFixture) beside it, and the per-suite directory tree stays in
// the suite: the tags differ by design.
//
// Its own header, not a member of core_test_helpers.h: that header is
// included by suites that never build a Core (the widget suites) and must
// not make them pay for Core's includes.

#include <memory>

#include "core.h"
#include "core_test_helpers.h"

class HeadlessCore {
  protected:
    // A headless Core over the three fakes, built on first use. Lazy because
    // several tests in each suite drive a component directly and never touch
    // Core — constructing it eagerly would make them pay for a window-less
    // Core they never use.
    Core &core() {
        if(!m_core)
            m_core = std::make_unique<Core>(headlessDeps());
        return *m_core;
    }

    Core::Deps headlessDeps() {
        Core::Deps deps;
        deps.headless = true;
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
