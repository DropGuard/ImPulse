module;
#include "documentfwd.h"
#include "imagefwd.h"
#include <QtContainerFwd>
#include <memory>
#include <optional>

export module impulse.images;

export {
    // Null for missing images and non-animation documents. The decoder and
    // the concrete playback image stay inside this module.
    std::shared_ptr<const AnimationSource> animationSourceOf(const Image *image);

    class ImageFactory {
      public:
        // nullopt when the file is not a document type this app can open, or when
        // its decode produced no pixels (an undecodable file is absence, not a
        // "loaded" object holding a null image). Not a null shared_ptr: the hops
        // between here and the loader all have to name the case they are in, which
        // is the one thing a nullable pointer cannot ask of a compiler. The policy
        // is carried, never looked up: dispatch sites capture it on the UI thread
        // and the pool receives values.
        static std::optional<std::shared_ptr<Image>> createImage(const QString &path, bool scaled,
                                                                 const LoadPolicy &policy);
        // Classification, metadata, static pixels and animated playback use the
        // captured bytes without reopening the source path. Video playback remains
        // path-based because its streaming backend owns that input.
        static std::optional<std::shared_ptr<Image>> createImage(DocumentSource source, bool scaled,
                                                                 const LoadPolicy &policy);
    };

    // The UI thread never decodes by accident. createImage on the GUI thread with
    // no permit in scope is counted and named by a qWarning, which the dev
    // tripwire (QT_FATAL_WARNINGS=1) turns into an abort with a stack. The pool's
    // decodes run off the GUI thread and never ask. A call site that must decode
    // synchronously (a user action that cannot proceed without the pixels) holds
    // a permit whose argument says why; the reason lives at the call site, where
    // a reviewer reads it, so the object does not store it.
    class UiDecodePermit {
      public:
        explicit UiDecodePermit(const char *reason);
        ~UiDecodePermit();
        UiDecodePermit(const UiDecodePermit &) = delete;
        UiDecodePermit &operator=(const UiDecodePermit &) = delete;
        static bool held();
        // unpermitted GUI-thread decodes since process start
        static int unpermittedDecodes();
    };
}

std::shared_ptr<Image> decodeAnimation(DocumentInfo info, QByteArray bytes);
std::shared_ptr<Image> decodeStill(DocumentInfo info, const QByteArray &bytes, bool scaled, const LoadPolicy &policy);
