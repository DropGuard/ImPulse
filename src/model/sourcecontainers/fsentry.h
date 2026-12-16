#pragma once
#include <QString>
#include <filesystem>
#include "utils/stuff.h"

class FSEntry {
  public:
    FSEntry();
    FSEntry(QString _path, QString _name, std::uintmax_t _size, std::filesystem::file_time_type _modifyTime,
            bool _isDirectory);
    FSEntry(QString _path, QString _name, std::uintmax_t _size, bool _isDirectory);
    FSEntry(QString _path, QString _name, bool _isDirectory);
    bool operator==(const QString &anotherPath) const;

    QString path, name;
    std::uintmax_t size = 0;
    std::filesystem::file_time_type modifyTime;
    // Exact engine metadata for identity checks; modifyTime is a display conversion.
    qint64 mtimeMs = 0;
    bool metadataKnown = false;
    bool isDirectory = false;
    quint64 id = 0;
    quint64 contentRevision = 0;
};
