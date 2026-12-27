#pragma once
#include <QFileInfo>
#include "documenttype.h"
#include <QMap>
#include <QMimeType>
#include <QString>

// Classification and metadata travel with the captured file identity. No decoder
// or settings access is required to read them from an image or a draft.
struct DocumentInfo {
    QFileInfo fileInfo;
    DocumentType type = DocumentType::NONE;
    int exifOrientation = 0;
    QString format;
    QMap<QString, QString> exifTags;
    QMimeType mimeType;
};
