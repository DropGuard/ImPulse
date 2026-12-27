#include "navigationtrace.h"

#include <utility>

import impulse.diagnostics;

NavigationTrace::NavigationTrace(Metric metric, qint64 start)
    : delivery(metric), startUs(start), id(Diagnostics::nextId()) {
    Diagnostics::mark(delivery == Metric::OpenDelivery ? Event::OpenSubmitted : Event::NavigationSubmitted, id);
}

NavigationTrace::~NavigationTrace() {
    finish(Event::NavigationCancelled);
    stopDirectoryWatch();
}

void NavigationTrace::watchQueue() {
    if(std::exchange(watchingDelivery, false))
        Diagnostics::unwatch(delivery, id);
    Diagnostics::watch(Metric::NavigationQueue, startUs, id);
}

void NavigationTrace::execute() {
    Diagnostics::unwatch(Metric::NavigationQueue, id);
    if(!std::exchange(executed, true)) {
        Diagnostics::record(Metric::NavigationQueue, startUs, id);
        Diagnostics::mark(Event::NavigationExecuting, id);
    }
}

void NavigationTrace::watchDelivery() {
    if(!std::exchange(watchingDelivery, true))
        Diagnostics::watch(delivery, startUs, id);
}

void NavigationTrace::watchDirectory() {
    waitingForDirectory = true;
    Diagnostics::watch(Metric::DirectoryReady, startUs, id);
}

void NavigationTrace::stopDirectoryWatch() {
    if(std::exchange(waitingForDirectory, false))
        Diagnostics::unwatch(Metric::DirectoryReady, id);
}

void NavigationTrace::directoryReady() {
    stopDirectoryWatch();
    Diagnostics::record(Metric::DirectoryReady, startUs, id);
}

void NavigationTrace::finish(Event event, quint64 jobId) {
    if(std::exchange(finished, true))
        return;
    if(delivery == Metric::NavigationDelivery && !watchingDelivery)
        Diagnostics::unwatch(Metric::NavigationQueue, id);
    if(watchingDelivery)
        Diagnostics::unwatch(delivery, id);
    if(event == Event::ViewDelivered)
        Diagnostics::record(delivery, startUs, id);
    Diagnostics::mark(event, id, jobId);
}
