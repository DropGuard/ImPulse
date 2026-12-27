module;
#include "utils/documentfwd.h"
#include "documentidentityfwd.h"
#include <QtContainerFwd>
#include <optional>

export module impulse.documents;

export {
    namespace DocumentInput {
    // Keep video probes bounded. Image decoders and metadata readers share the captured bytes.
    inline constexpr qint64 ProbeBytes = 16 * 1024;
    std::optional<DocumentSource> capture(const QString &path, const LoadPolicy &policy);
    // Classification uses only the carried policy. A capture needs no further path read.
    DocumentInfo inspect(const DocumentSource &source, const LoadPolicy &policy);
    DocumentInfo inspect(const QString &path, const LoadPolicy &policy);
    // Foreground metadata reads since startup, observed by the cold-open tests.
    int guiThreadExifReads();
    QByteArray digestOf(const QByteArray &bytes);
    // A closed-before-return shared read. Empty on failure.
    QByteArray sourceDigest(const QString &path);

    bool matchesDestination(const SaveReceipt &receipt, const QString &destination);
    bool mirrorMatchesStamp(const MirrorSnapshot &mirror, const DiskStamp &stamp);
    // one stat of the disk as it stands now: the stamp a binding captures, and
    // the one a delivery's freshness check re-takes
    DiskStamp diskStampFor(const QString &path);
    }
}

// Both the bounded header probe and full classification must agree on which
// image formats take precedence over a video suffix or playback preference.
namespace DocumentInput {
QByteArray imageFormat(const QByteArray &mime, const QByteArray &suffix);
}
