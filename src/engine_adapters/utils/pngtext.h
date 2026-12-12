#pragma once

#include <QHash>
#include <QString>

// Synchronous metadata-only reader, callable from any worker.
QHash<QString, QString> pngTextKeys(const QString &path) noexcept;
