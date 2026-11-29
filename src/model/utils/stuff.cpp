#include "stuff.h"

StdString toStdString(const QString &str) {
#ifdef _WIN32
    return str.toStdWString();
#else
    return str.toStdString();
#endif
}
