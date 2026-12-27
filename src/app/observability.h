#pragma once

#include <QString>

namespace Observability {
// Install the session log and Rust sink before starting diagnostics.
void installLogging(const QString &cacheDir);
}
