#pragma once

#include <optional>

#include "utils/imagelib.h"
#include "sourcecontainers/documentinfo.h"
#include "sourcecontainers/image.h"
#include "sourcecontainers/imageanimated.h"
#include "sourcecontainers/imagestatic.h"
#include "sourcecontainers/video.h"
#include "sourcecontainers/loadpolicy.h"

class ImageFactory {
  public:
    // nullopt when the file is not a document type this app can open, or when
    // its decode produced no pixels (an undecodable file is absence, not a
    // "loaded" object holding a null image). Not a null shared_ptr: the hops
    // between here and the loader all have to name the case they are in, which
    // is the one thing a nullable pointer cannot ask of a compiler. The policy
    // is carried, never looked up: dispatch sites capture it on the UI thread
    // (LoadPolicy::fromSettings) and the pool receives values.
    static std::optional<std::shared_ptr<Image>> createImage(const QString &path, bool scaled,
                                                             const LoadPolicy &policy);
    // Static classification, metadata and pixels use the captured bytes without
    // reopening the source path. ANIMATED and VIDEO retain their existing
    // path-based playback/decode; this is not a snapshot guarantee for them.
    static std::optional<std::shared_ptr<Image>> createImage(DocumentInfo::Source source, bool scaled,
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
