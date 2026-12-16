#pragma once

#include <QByteArray>
#include <QtCore/qtenvironmentvariables.h>

// Diagnostic switches are enabled only by the literal value "1"; any other
// value (including "0") disables them.
inline bool environmentFlag(const char *name) {
    return qgetenv(name) == QByteArrayLiteral("1");
}
