#pragma once

#include <utility>
#include "components/directorymanager/directorymanager.h"
#include "components/directorymanager/enginebridge.h"

// Replays a historical publication without racing the live watcher. Rows still
// enter the mirror only through DirectoryManager's production writer.
class DirectoryManagerTestPeer {
  public:
    static void publish(DirectoryManager &manager, EngineBridge::Snapshot snapshot) {
        manager.applySnapshot(std::move(snapshot));
    }
};
