#pragma once

#include "utils/diagnostics.h"

#include <utility>

// One traced navigation request/command. The handle travels through the FIFO,
// sibling retries and landings; dropping the last owner cancels its trace.
class NavigationTrace {
  public:
    using Metric = Diagnostics::Metric;
    using Event = Diagnostics::Event;

    explicit NavigationTrace(Metric metric, qint64 start);
    ~NavigationTrace();

    void watchQueue();
    void execute();
    void watchDelivery();
    void watchDirectory();
    void stopDirectoryWatch();
    void directoryReady();
    void finish(Event event, quint64 jobId = 0);

    const Metric delivery;
    const qint64 startUs;
    const quint64 id = Diagnostics::nextId();
    bool executed = false;
    bool watchingDelivery = false;
    bool waitingForDirectory = false;
    bool finished = false;
};
