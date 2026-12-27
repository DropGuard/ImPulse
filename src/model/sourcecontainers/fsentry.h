#pragma once
#include <QString>
#include <cstdint>

class FSEntry {
  public:
    FSEntry();
    FSEntry(QString _path, QString _name, bool _isDirectory);
    bool operator==(const QString &anotherPath) const;

    QString path, name;
    std::uintmax_t size = 0;
    qint64 mtimeMs = 0;
    bool metadataKnown = false;
    bool isDirectory = false;
    quint64 id = 0;
    quint64 contentRevision = 0;
};
