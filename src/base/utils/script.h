#pragma once

#include <QString>

class Script {
  public:
    Script() = default;
    explicit Script(const QString &cmd) : command(cmd) {
    }
    QString command;
};
