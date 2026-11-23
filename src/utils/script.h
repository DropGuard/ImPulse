#pragma once

#include <QString>

class Script {
  public:
    Script();
    explicit Script(const QString &cmd);
    QString command;
};
