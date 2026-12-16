#pragma once

#include <QString>

// Process-local diagnostics. Only numeric context crosses the recording API.
namespace Diagnostics {

enum class Metric : quint8 {
    NavigationQueue,
    NavigationDelivery,
    OpenDelivery,
    DirectoryReady,
    Startup,
    ApplicationInit,
    CommandLine,
    StyleInit,
    LoggingInit,
    SettingsInit,
    ServicesInit,
    CoreInit,
    WindowShow,
    PngPreview,
    ImagePublish,
    StaticPresentation,
    PixmapConversion,
    ViewerUpdate,
    PixmapInstall,
    Snapshot,
    EngineScan,
    EngineMetadata,
    EngineInstall,
    EngineQueue,
    ForegroundQueue,
    BackgroundQueue,
    Loader,
    LoaderDelivery,
    Thumbnail,
    Scaler,
    Decode,
    Resample,
    Sharpen,
    GuiEvent,
    Count
};

enum class Event : quint8 {
    NavigationSubmitted,
    NavigationExecuting,
    NavigationSuperseded,
    NavigationCancelled,
    OpenSubmitted,
    ViewDelivered,
    CacheHit,
    CacheMiss,
    Count
};

// One session per application. Start before Core, stop after its workers join.
class Session {
  public:
    explicit Session(const QString &directory);
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

  private:
    bool m_started = false;
};

bool enabled();
// Startup checkpoints precede the recorder. Use its steady clock even then.
qint64 startupCheckpointUs();
qint64 nowUs();
quint64 nextId();
void record(Metric metric, qint64 startUs, quint64 id = 0, qint64 endUs = 0);
void mark(Event event, quint64 id = 0, quint64 jobId = 0);
// The oldest queued navigation and the current foreground delivery can time
// out independently, including when the GUI is unable to process a timer.
void watch(Metric metric, qint64 startUs, quint64 id);
void unwatch(Metric metric, quint64 id);
// Rust reports elapsed milliseconds. Metadata is accumulated inside the scan.
void listing(quint64 session, quint64 scanMs, quint64 metadataMs, quint64 installMs, quint64 queueMs);

} // namespace Diagnostics
