#pragma once

#include <QtGlobal>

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
} // namespace Diagnostics
