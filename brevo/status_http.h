#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Request handling for the read-only status page. Kept free of Arduino types so
// the host tests exercise the same code the device runs.

constexpr size_t STATUS_REQUEST_MAX_BYTES = 512;
constexpr size_t STATUS_BODY_MAX_BYTES = 640;

enum class StatusFeed { NeedMore, Complete, TooLarge };
enum class StatusRoute { Status, NotFound, BadMethod, BadRequest };

// Keeps the request line and finds the end of the headers without storing them.
class StatusRequestReader {
 public:
  StatusFeed feed(char c) {
    // Bytes after the end of the headers must not alter the stored request line.
    if (done_) return StatusFeed::Complete;
    if (received_ >= STATUS_REQUEST_MAX_BYTES) return StatusFeed::TooLarge;
    ++received_;
    if (c == '\r') return StatusFeed::NeedMore;
    if (c == '\n') {
      if (lineLength_ == 0) {
        // Some clients send a blank line before the request line (RFC 9112, 2.2).
        if (onRequestLine_) return StatusFeed::NeedMore;
        done_ = true;
        return StatusFeed::Complete;
      }
      onRequestLine_ = false;
      lineLength_ = 0;
      return StatusFeed::NeedMore;
    }
    ++lineLength_;
    if (!onRequestLine_) return StatusFeed::NeedMore;
    if (length_ + 1 < sizeof(line_)) {
      line_[length_++] = c;
    } else {
      truncated_ = true;
    }
    return StatusFeed::NeedMore;
  }

  StatusRoute route() const {
    if (truncated_ || length_ == 0) return StatusRoute::BadRequest;
    if (length_ < 4 || memcmp(line_, "GET ", 4) != 0) return StatusRoute::BadMethod;
    // The whole line must match, so nothing may follow the version digit.
    static const char wanted[] = "GET /status HTTP/1.";
    const size_t wantedLength = sizeof(wanted) - 1;
    bool exact = length_ == wantedLength + 1 &&
                 memcmp(line_, wanted, wantedLength) == 0 &&
                 line_[wantedLength] >= '0' && line_[wantedLength] <= '9';
    return exact ? StatusRoute::Status : StatusRoute::NotFound;
  }

 private:
  char line_[48] = {};
  size_t length_ = 0;
  size_t lineLength_ = 0;
  size_t received_ = 0;
  bool onRequestLine_ = true;
  bool truncated_ = false;
  bool done_ = false;
};

struct StatusSnapshot {
  const char* firmware;
  const char* wifiProfile;  // "primary", "fallback" or "none"
  uint32_t uptimeSeconds;
  uint32_t utc;
  int resetReason;
  bool doorOpen;
  uint32_t doorChanges;
  uint32_t lastChangeUptimeMs;
  uint32_t lastChangeUtc;
  int rssiDbm;
  uint32_t queued;
  uint32_t dropped;
  uint32_t emailsAccepted;
  uint32_t emailFailures;
  uint32_t lastEmailOkUtc;
  uint32_t lastEmailFailUtc;
  uint32_t heap;
  uint32_t minHeap;
  uint32_t sensorStack;
  uint32_t statusStack;
};

// Returns the body length, or -1 when it does not fit. Both string fields are
// fixed literals chosen by the firmware, so nothing here needs JSON escaping.
// Their lengths are capped so a long label cannot push the body past the buffer.
inline int formatStatusJson(char* out, size_t size, const StatusSnapshot& s) {
  auto ul = [](uint32_t value) { return static_cast<unsigned long>(value); };
  int length = snprintf(
      out, size,
      "{\"firmware\":\"%.48s\",\"uptime_s\":%lu,\"utc\":%lu,\"reset_reason\":%d,"
      "\"door\":\"%s\",\"door_changes\":%lu,\"last_change_uptime_ms\":%lu,"
      "\"last_change_utc\":%lu,\"wifi\":\"%.8s\",\"rssi_dbm\":%d,"
      "\"queued\":%lu,\"dropped\":%lu,\"emails_accepted\":%lu,"
      "\"email_failed_attempts\":%lu,\"last_email_ok_utc\":%lu,"
      "\"last_email_fail_utc\":%lu,\"heap\":%lu,\"min_heap\":%lu,"
      "\"sensor_stack\":%lu,\"status_stack\":%lu}\n",
      s.firmware, ul(s.uptimeSeconds), ul(s.utc), s.resetReason,
      s.doorOpen ? "OPEN" : "CLOSED", ul(s.doorChanges), ul(s.lastChangeUptimeMs),
      ul(s.lastChangeUtc), s.wifiProfile, s.rssiDbm,
      ul(s.queued), ul(s.dropped), ul(s.emailsAccepted),
      ul(s.emailFailures), ul(s.lastEmailOkUtc),
      ul(s.lastEmailFailUtc), ul(s.heap), ul(s.minHeap),
      ul(s.sensorStack), ul(s.statusStack));
  if (length < 0 || static_cast<size_t>(length) >= size) return -1;
  return length;
}
