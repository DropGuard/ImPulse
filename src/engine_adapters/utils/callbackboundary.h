#pragma once
#include <QtGlobal>
#include <utility>

// Callback payloads can allocate. Allocation failure and unexpected C++ bugs
// cannot be recovered across Rust's non-unwinding C ABI. Terminate here, before
// control can unwind into Rust. This helper deliberately does not erase an
// ordinary operation's status/payload.
namespace CallbackBoundary {
template <typename Function> void invoke(Function &&function) noexcept {
    try {
        std::forward<Function>(function)();
    } catch(...) {
        qFatal("C ABI callback threw a C++ exception");
    }
}
}
