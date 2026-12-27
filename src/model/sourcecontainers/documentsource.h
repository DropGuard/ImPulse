#pragma once

#include <QByteArray>
#include <QFileInfo>

struct DocumentSource {
    QFileInfo fileInfo;
    QByteArray bytes;
};
