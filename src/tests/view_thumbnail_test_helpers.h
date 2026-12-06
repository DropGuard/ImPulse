#pragma once

#include "gtest_qt.h"
#include "sourcecontainers/thumbnail.h"
#include <QApplication>
#include <QList>
#include <QSet>
#include <QSignalSpy>
#include <cmath>
#include <memory>

namespace viewtest {
// Both production views accept device-pixel-sized thumbnails. Keep each caller
// on its actual view path while sharing the delivery data and request decoding.
template <typename View> std::shared_ptr<Thumbnail> acceptedThumbnail(const View &view, const QString &name) {
    const int size = static_cast<int>(std::floor(view.thumbnailSize() * qApp->devicePixelRatio()));
    return std::make_shared<Thumbnail>(name, QString(), size, std::make_shared<QImage>(16, 16, QImage::Format_RGB32));
}

inline QSet<int> requestedRows(const QSignalSpy &requests) {
    QSet<int> rows;
    for(const auto &call : requests) {
        const auto indices = call.at(0).value<QList<int>>();
        for(int index : indices)
            rows.insert(index);
    }
    return rows;
}

template <typename View> void expectFarDeliveryKept(View &view, int rowCount, int farRow) {
    view.populate(rowCount);
    view.show();
    view.setThumbnail(farRow, acceptedThumbnail(view, QStringLiteral("far.png")));
    QSignalSpy requests(&view, &View::thumbnailsRequested);
    ASSERT_TRUE(requests.isValid());
    view.focusOn(farRow);
    QTest::qWait(250); // past the view's delayed thumbnail load
    const QSet<int> requested = requestedRows(requests);
    ASSERT_FALSE(requested.isEmpty()) << "nothing near the far row was requested";
    EXPECT_FALSE(requested.contains(farRow)) << "the delivered far row was requested again";
}
} // namespace viewtest
