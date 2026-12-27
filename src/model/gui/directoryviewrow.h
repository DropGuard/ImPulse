#pragma once
#include <QString>

struct DirectoryViewRow {
    int previousIndex = -1;
    QString newName = {};
    bool contentChanged = false;
};
