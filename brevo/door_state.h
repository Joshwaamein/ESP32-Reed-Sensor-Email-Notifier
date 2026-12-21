#pragma once

#include <stdint.h>

struct DoorEvent {
  uint32_t observedAtMs;
  uint32_t observedAtUtc;
  bool open;
};

class DoorMonitor {
 public:
  DoorMonitor(bool open, uint32_t now)
      : rawOpen_(open), stableOpen_(open), changedAt_(now) {}

  bool update(bool open, uint32_t now) {
    if (open != rawOpen_) {
      rawOpen_ = open;
      changedAt_ = now;
    }
    if (rawOpen_ == stableOpen_ || uint32_t(now - changedAt_) < 50) {
      return false;
    }
    stableOpen_ = rawOpen_;
    return true;
  }

  bool isOpen() const { return stableOpen_; }

 private:
  bool rawOpen_;
  bool stableOpen_;
  uint32_t changedAt_;
};

class RetryGate {
 public:
  explicit RetryGate(uint32_t delayMs) : delayMs_(delayMs) {}

  bool ready(uint32_t now) const {
    return !waiting_ || uint32_t(now - finishedAt_) >= delayMs_;
  }

  void failed(uint32_t now) {
    finishedAt_ = now;
    waiting_ = true;
  }

  void succeeded() { waiting_ = false; }

 private:
  uint32_t delayMs_;
  uint32_t finishedAt_ = 0;
  bool waiting_ = false;
};