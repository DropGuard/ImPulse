module;
#include "diagnostictypes.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>

module impulse.diagnostics;

namespace Diagnostics {
namespace {
using Clock = std::chrono::steady_clock;

struct Definition {
    const char *name = nullptr;
    qint64 thresholdUs = 0;
};
constexpr Definition metrics[] = {{"Navigation queue", 200000},
                                  {"Navigation delivery", 500000},
                                  {"Open delivery", 1000000},
                                  {"Directory ready", 1000000},
                                  {"Startup to GUI", 1000000},
                                  {"QApplication initialization"},
                                  {"Application identity and CLI"},
                                  {"Style and type registration"},
                                  {"Cache and logging setup"},
                                  {"Input and settings"},
                                  {"Application services"},
                                  {"Core construction"},
                                  {"Show window"},
                                  {"PNG preview"},
                                  {"Publish image"},
                                  {"Present static image"},
                                  {"QPixmap conversion"},
                                  {"Viewer update"},
                                  {"Install pixmap"},
                                  {"Snapshot"},
                                  {"Engine scan"},
                                  {"Engine metadata"},
                                  {"Engine install"},
                                  {"Engine notice queue"},
                                  {"Foreground queue", 100000},
                                  {"Background queue"},
                                  {"Loader job"},
                                  {"Loader result delivery"},
                                  {"Thumbnail job"},
                                  {"Scaler job", 500000},
                                  {"Image decode"},
                                  {"Resample"},
                                  {"Sharpen"},
                                  {"GUI event", 100000}};
constexpr const char *events[] = {"Navigation submitted",
                                  "Navigation executing",
                                  "Navigation superseded",
                                  "Navigation cancelled",
                                  "Open submitted",
                                  "View delivered",
                                  "Cache hit",
                                  "Cache miss"};
static_assert(std::size(metrics) == size_t(Metric::Count));
static_assert(std::size(events) == size_t(Event::Count));

constexpr qint64 boundsUs[] = {0,      10,      25,      50,      100,     250,     500,      1000,
                               2000,   4000,    8000,    12000,   16000,   20000,   25000,    33000,
                               50000,  75000,   100000,  150000,  200000,  250000,  350000,   500000,
                               750000, 1000000, 1500000, 2000000, 3000000, 5000000, 10000000, 30000000};
static_assert(std::ranges::is_sorted(boundsUs));

struct Histogram {
    std::array<qint64, std::size(boundsUs) + 1> buckets{};
    qint64 count = 0;
    qint64 maximum = 0;
    qint64 slow = 0;

    void add(qint64 duration, bool overBudget) {
        const auto bound = std::ranges::lower_bound(boundsUs, duration);
        ++buckets[size_t(bound - std::begin(boundsUs))];
        ++count;
        maximum = std::max(maximum, duration);
        slow += overBudget;
    }

    qint64 percentile(int percent) const {
        qint64 rank = (count * percent + 99) / 100;
        for(size_t i = 0; i < std::size(boundsUs); ++i) {
            rank -= buckets[i];
            if(rank <= 0)
                return std::min(maximum, boundsUs[i]);
        }
        return maximum;
    }
};

struct Summary {
    std::array<Histogram, std::size(metrics)> latency{};
    std::array<qint64, std::size(events)> counts{};

    QJsonObject json() const {
        QJsonObject durations;
        for(size_t i = 0; i < latency.size(); ++i) {
            const auto &h = latency[i];
            if(h.count)
                durations[metrics[i].name] = QJsonObject{{"count", h.count},
                                                         {"max_us", h.maximum},
                                                         {"p50_upper_us", h.percentile(50)},
                                                         {"p95_upper_us", h.percentile(95)},
                                                         {"p99_upper_us", h.percentile(99)},
                                                         {"threshold_us", metrics[i].thresholdUs},
                                                         {"slow", h.slow}};
        }
        QJsonObject totals;
        for(size_t i = 0; i < counts.size(); ++i)
            totals[events[i]] = counts[i];
        return {{"latency", durations}, {"events", totals}};
    }
};

enum class Kind {
    Span,
    Mark,
    Sample,
    Timeout
};
struct Entry {
    Kind kind = Kind::Span;
    const char *name = nullptr;
    qint64 start = 0;
    qint64 duration = 0;
    quint64 id = 0;
    quint64 thread = 0;
    quint64 jobId = 0;
};

quint64 threadNumber() {
    static std::atomic<quint64> serial{0};
    static thread_local const auto number = ++serial;
    return number;
}

// Perfetto's JSON importer treats crossing spans on a single track as
// nested. Give concurrent operations independent logical lanes, retaining
// the reporting thread and correlation ID as queryable arguments.
QJsonArray timeline(std::vector<Entry> &entries) {
    std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.start < b.start;
    });
    using Lane = std::pair<qint64, int>; // next free timestamp, logical track
    std::priority_queue<Lane, std::vector<Lane>, std::greater<>> lanes;
    QJsonArray result;
    const auto pid = QCoreApplication::applicationPid();
    for(const auto &entry : entries) {
        QJsonObject args{{"id", qint64(entry.id)}, {"thread", qint64(entry.thread)}};
        if(entry.jobId)
            args["job_id"] = qint64(entry.jobId);
        QJsonObject row{{"name", entry.name}, {"pid", pid}, {"ts", entry.start}, {"tid", 1}};
        if(entry.kind == Kind::Span) {
            int track = int(lanes.size()) + 2;
            if(!lanes.empty() && lanes.top().first <= entry.start) {
                track = lanes.top().second;
                lanes.pop();
            }
            lanes.emplace(entry.start + entry.duration, track);
            row["tid"] = track;
            row["ph"] = "X";
            row["dur"] = entry.duration;
        } else {
            row["ph"] = "i";
            row["s"] = "t";
            if(entry.kind == Kind::Timeout) {
                row["name"] = QString::fromLatin1(entry.name) + " timeout";
                args["elapsed_us"] = entry.duration;
            } else if(entry.kind == Kind::Sample)
                args["sample_us"] = entry.duration;
        }
        row["args"] = args;
        result.append(row);
    }
    return result;
}

void save(const QString &path, const QJsonObject &data) {
    QSaveFile file(path);
    const auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
    if(!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        fprintf(stderr, "[diagnostics] %s: %s\n", qPrintable(path), qPrintable(file.errorString()));
        return;
    }
    const QDir directory = QFileInfo(path).dir();
    const auto pattern = path.endsWith(".trace.json") ? "impulse-*.trace.json" : "impulse-*.metrics.json";
    const auto files = directory.entryList({pattern}, QDir::Files, QDir::Time);
    for(qsizetype i = 10; i < files.size(); ++i)
        QFile::remove(directory.filePath(files[i]));
}

qint64 timestamp() {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}

struct Watch {
    qint64 start = 0;
    quint64 id = 0;
};

struct Recorder {
    explicit Recorder(const QString &directory)
        : prefix(directory + "/impulse-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-hhmmsszzz-") +
                 QString::number(QCoreApplication::applicationPid())) {
    }

    QString prefix;
    std::thread writer;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    bool triggered = false;
    Summary summary;
    std::array<Watch, std::size(metrics)> watches{};
    std::array<Entry, 16384> ring{};
    size_t written = 0;

    void append(const Entry &entry) {
        ring[written % ring.size()] = entry;
        ++written;
    }

    void observe(Metric metric, Kind kind, qint64 start, qint64 duration, quint64 id) {
        const auto &def = metrics[size_t(metric)];
        const bool slow = def.thresholdUs && duration >= def.thresholdUs;
        summary.latency[size_t(metric)].add(duration, slow);
        append({kind, def.name, start, duration, id, threadNumber()});
        if(slow && !triggered) {
            triggered = true;
            wake.notify_one();
        }
    }

    qint64 checkWatches(qint64 now) {
        qint64 next = 0;
        for(size_t i = 0; i < watches.size(); ++i) {
            auto &watch = watches[i];
            if(!watch.start)
                continue;
            const auto deadline = watch.start + metrics[i].thresholdUs;
            if(now >= deadline) {
                append({Kind::Timeout, metrics[i].name, now, now - watch.start, watch.id, threadNumber()});
                watch = {};
                triggered = true;
            } else if(!next || deadline < next)
                next = deadline;
        }
        return next;
    }

    struct WriterState {
        int capture = 0;
        qint64 followUp = 0;
        size_t capturedThrough = 0;
    };

    std::vector<Entry> ringSnapshot() const {
        const auto count = std::min(written, ring.size());
        std::vector<Entry> snapshot;
        snapshot.reserve(count);
        for(size_t i = written - count; i < written; ++i)
            snapshot.push_back(ring[i % ring.size()]);
        return snapshot;
    }

    void waitForPublication(std::unique_lock<std::mutex> &lock, qint64 now, qint64 deadline, qint64 followUp) {
        if(followUp && (!deadline || followUp < deadline))
            deadline = followUp;
        if(deadline)
            wake.wait_for(lock, std::chrono::microseconds(deadline - now));
        else
            wake.wait(lock);
    }

    void openCapture(WriterState &state, qint64 now) {
        ++state.capture;
        state.followUp = now + 5000000;
        state.capturedThrough = written;
    }

    void closeCapture(WriterState &state) {
        // Keep the initial file if the ring wrapped past its trigger.
        if(written - state.capturedThrough >= ring.size())
            ++state.capture;
        state.followUp = 0;
    }

    void run() {
        WriterState state;
        for(;;) {
            std::unique_lock lock(mutex);
            const auto now = timestamp();
            const auto deadline = checkWatches(now);
            // Publish immediately, even if the watched operation never returns.
            // Coalesce the next five seconds into an update of the same file.
            const bool begin = triggered && !state.followUp;
            const bool finish = state.followUp && (now >= state.followUp || stopping);
            if(!begin && !finish && !stopping) {
                waitForPublication(lock, now, deadline, state.followUp);
                continue;
            }
            if(begin)
                openCapture(state, now);
            if(finish)
                closeCapture(state);
            const bool done = stopping;
            const auto totals = summary;
            triggered = false;
            auto snapshot = (begin || finish) ? ringSnapshot() : std::vector<Entry>{};
            lock.unlock();
            if(!snapshot.empty())
                save(prefix + "-" + QString::number(state.capture) + ".trace.json",
                     {{"traceEvents", timeline(snapshot)}});
            save(prefix + ".metrics.json", totals.json());
            if(done)
                return;
        }
    }
};

// Session lifetime encloses the GUI and all producers. The writer never calls
// back into a producer, and never holds the recorder mutex across file I/O.
std::atomic<Recorder *> current{nullptr};
} // namespace

Session::Session(const QString &directory) {
    const bool requested = qEnvironmentVariableIsSet("QIMGV_DIAGNOSTICS")
                               ? qEnvironmentVariable("QIMGV_DIAGNOSTICS") == "1"
                               : qEnvironmentVariable("QIMGV_DEBUG") == "1";
    if(!requested || enabled())
        return;
    if(!QDir().mkpath(directory)) {
        fprintf(stderr, "[diagnostics] cannot create %s\n", qPrintable(directory));
        return;
    }
    auto recorder = std::make_unique<Recorder>(directory);
    try {
        recorder->writer = std::thread(&Recorder::run, recorder.get());
    } catch(const std::system_error &error) {
        fprintf(stderr, "[diagnostics] %s\n", error.what());
        return;
    }
    fprintf(stderr, "[diagnostics] %s\n", qPrintable(recorder->prefix));
    current.store(recorder.release());
    m_started = true;
}

Session::~Session() {
    if(!m_started)
        return;
    std::unique_ptr<Recorder> recorder(current.exchange(nullptr));
    {
        const std::lock_guard lock(recorder->mutex);
        recorder->stopping = true;
    }
    recorder->wake.notify_one();
    recorder->writer.join();
}

bool enabled() {
    return current.load() != nullptr;
}

qint64 startupCheckpointUs() {
    return timestamp();
}

qint64 nowUs() {
    return enabled() ? timestamp() : 0;
}

quint64 nextId() {
    static std::atomic<quint64> sequence{0};
    return enabled() ? ++sequence : 0;
}

void record(Metric metric, qint64 startUs, quint64 id, qint64 endUs) {
    auto *recorder = current.load();
    if(!recorder || !startUs)
        return;
    if(!endUs)
        endUs = timestamp();
    const std::lock_guard lock(recorder->mutex);
    recorder->observe(metric, Kind::Span, startUs, endUs - startUs, id);
}

void mark(Event event, quint64 id, quint64 jobId) {
    if(auto *recorder = current.load()) {
        const std::lock_guard lock(recorder->mutex);
        ++recorder->summary.counts[size_t(event)];
        recorder->append({Kind::Mark, events[size_t(event)], timestamp(), 0, id, threadNumber(), jobId});
    }
}

void watch(Metric metric, qint64 startUs, quint64 id) {
    if(auto *recorder = current.load()) {
        const std::lock_guard lock(recorder->mutex);
        recorder->watches[size_t(metric)] = {startUs, id};
        recorder->wake.notify_one();
    }
}

void unwatch(Metric metric, quint64 id) {
    if(auto *recorder = current.load()) {
        const std::lock_guard lock(recorder->mutex);
        auto &watch = recorder->watches[size_t(metric)];
        if(watch.id == id)
            watch = {};
    }
}

void listing(quint64 session, quint64 scanMs, quint64 metadataMs, quint64 installMs, quint64 queueMs) {
    if(auto *recorder = current.load()) {
        const auto now = timestamp();
        const std::lock_guard lock(recorder->mutex);
        recorder->observe(Metric::EngineScan, Kind::Sample, now, qint64(scanMs) * 1000, session);
        recorder->observe(Metric::EngineMetadata, Kind::Sample, now, qint64(metadataMs) * 1000, session);
        recorder->observe(Metric::EngineInstall, Kind::Sample, now, qint64(installMs) * 1000, session);
        recorder->observe(Metric::EngineQueue, Kind::Sample, now, qint64(queueMs) * 1000, session);
    }
}

} // namespace Diagnostics
