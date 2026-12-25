#pragma once

class ICropSurface {
  public:
    virtual ~ICropSurface() = default;
    virtual void toggle() = 0;
    virtual bool isActive() const = 0;
};
