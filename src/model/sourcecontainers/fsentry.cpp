#include "fsentry.h"

FSEntry::FSEntry() {
}

FSEntry::FSEntry(QString _path, QString _name, bool _isDirectory)
    : path(_path), name(_name), isDirectory(_isDirectory) {
}
bool FSEntry::operator==(const QString &anotherPath) const {
    return this->path == anotherPath;
}
