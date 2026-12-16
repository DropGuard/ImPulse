#pragma once

#include <QByteArray>
#include <QImage>
#include <QSize>

// Decode captured PNG bytes with Rust into the format selected by the PNG header.
QImage decodePng(const QByteArray &bytes, QSize expectedSize, QImage::Format outputFormat);
