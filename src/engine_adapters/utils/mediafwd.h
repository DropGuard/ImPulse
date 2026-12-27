#pragma once
#include <QtContainerFwd>

// This adapter layer has no dependency on qimgv_base. Keep Qt implementations
// out of the interface and the FFI declarations in the implementation units.
QT_BEGIN_NAMESPACE
class QSize;
QT_END_NAMESPACE
