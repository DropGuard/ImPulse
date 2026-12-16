#pragma once

#include <QString>
#include <memory>

namespace Diagnostics {
class Session;
}

namespace Observability {

// Composition-root helper: installs the session log and Rust log sink, then
// starts the diagnostics recorder. The returned session must outlive Core and
// its workers.
std::unique_ptr<Diagnostics::Session> install(const QString &cacheDir);

} // namespace Observability
