#pragma once
#include <QtGlobal>

namespace CodecAdapter {
[[noreturn]] inline void allocationFailure() {
    qFatal("codec allocation failed");
}
[[noreturn]] inline void unexpectedException() {
    qFatal("unexpected codec exception");
}
}
