#include "../brevo/status_http.h"
#include <cassert>
#include <iostream>
#include <string>

struct Outcome {
  StatusFeed feed;
  StatusRoute route;
  size_t consumed;
};

// Feeds bytes until the reader stops asking for more, as the device loop does.
Outcome run(const std::string& request) {
  StatusRequestReader reader;
  StatusFeed state = StatusFeed::NeedMore;
  size_t consumed = 0;
  while (state == StatusFeed::NeedMore && consumed < request.size()) {
    state = reader.feed(request[consumed++]);
  }
  return {state, reader.route(), consumed};
}

StatusSnapshot typical() {
  StatusSnapshot s{};
  s.firmware = "test-firmware";
  s.wifiProfile = "primary";
  s.uptimeSeconds = 60;
  s.utc = 1700000000;
  s.resetReason = 1;
  s.doorOpen = true;
  s.rssiDbm = -50;
  s.heap = 200000;
  s.minHeap = 190000;
  s.sensorStack = 3000;
  s.statusStack = 4000;
  return s;
}

StatusSnapshot largest() {
  StatusSnapshot s{};
  s.firmware = "test-firmware";
  s.wifiProfile = "fallback";
  s.uptimeSeconds = s.utc = s.doorChanges = s.lastChangeUptimeMs = UINT32_MAX;
  s.lastChangeUtc = s.queued = s.dropped = s.emailsAccepted = UINT32_MAX;
  s.emailFailures = s.lastEmailOkUtc = s.lastEmailFailUtc = UINT32_MAX;
  s.heap = s.minHeap = s.sensorStack = s.statusStack = UINT32_MAX;
  s.resetReason = -2147483647 - 1;
  s.rssiDbm = -2147483647 - 1;
  s.doorOpen = false;
  return s;
}

// Every field differs, so two swapped arguments in the format call show up.
StatusSnapshot distinct() {
  StatusSnapshot s{};
  s.firmware = "distinct";
  s.wifiProfile = "none";
  s.uptimeSeconds = 101;
  s.utc = 102;
  s.resetReason = 103;
  s.doorOpen = false;
  s.doorChanges = 104;
  s.lastChangeUptimeMs = 105;
  s.lastChangeUtc = 106;
  s.rssiDbm = -107;
  s.queued = 108;
  s.dropped = 109;
  s.emailsAccepted = 110;
  s.emailFailures = 111;
  s.lastEmailOkUtc = 112;
  s.lastEmailFailUtc = 113;
  s.heap = 114;
  s.minHeap = 115;
  s.sensorStack = 116;
  s.statusStack = 117;
  return s;
}

int main() {
  // The one supported request, with CRLF and with bare LF line endings.
  Outcome ok = run("GET /status HTTP/1.1\r\nHost: sensor\r\nAccept: */*\r\n\r\n");
  assert(ok.feed == StatusFeed::Complete && ok.route == StatusRoute::Status);
  Outcome bare = run("GET /status HTTP/1.0\n\n");
  assert(bare.feed == StatusFeed::Complete && bare.route == StatusRoute::Status);

  // Reading stops at the blank line; a body after it is never consumed.
  std::string withBody = "GET /status HTTP/1.1\r\n\r\nBODY";
  assert(run(withBody).consumed == withBody.size() - 4);

  // Anything else is refused, including near misses on the path.
  assert(run("GET / HTTP/1.1\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /statusx HTTP/1.1\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status?x=1 HTTP/1.1\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("get /status HTTP/1.1\r\n\r\n").route == StatusRoute::BadMethod);
  assert(run("POST /status HTTP/1.1\r\n\r\n").route == StatusRoute::BadMethod);
  assert(run(std::string("GET /st\0tus HTTP/1.1\r\n\r\n", 24)).route == StatusRoute::NotFound);

  // Nothing may follow the version, and the version must be HTTP/1.x.
  assert(run("GET /status \r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status HTTP/1.1 junk\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status HTTP/1.1 \r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status HTTP/1.x\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status HTTP/2\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GET /status HTTP/1.\r\n\r\n").route == StatusRoute::NotFound);
  assert(run(std::string("GET /status HTTP/1.1\0\r\n\r\n", 25)).route == StatusRoute::NotFound);
  assert(run("GET /status HTTP/1.1\xff\r\n\r\n").route == StatusRoute::NotFound);
  assert(run("GE\r\n\r\n").route == StatusRoute::BadMethod);

  // Blank lines before the request line are skipped, and alone they never
  // complete a request, so the device's timeout answers them.
  Outcome leading = run("\r\n\nGET /status HTTP/1.1\r\n\r\n");
  assert(leading.feed == StatusFeed::Complete && leading.route == StatusRoute::Status);
  assert(run("\r\n").feed == StatusFeed::NeedMore);
  assert(run("\r\n\r\n\r\n").feed == StatusFeed::NeedMore);
  assert(run("GET /status HTTP/1.1\r").feed == StatusFeed::NeedMore);

  // Bytes fed after completion change nothing.
  StatusRequestReader finished;
  for (char c : std::string("GET / HTTP/1.1\r\n\r\n")) finished.feed(c);
  assert(finished.route() == StatusRoute::NotFound);
  for (char c : std::string("GET /status HTTP/1.1\r\n\r\n")) {
    assert(finished.feed(c) == StatusFeed::Complete);
  }
  assert(finished.route() == StatusRoute::NotFound);

  // The request line buffer holds 47 characters. One more is refused, even
  // when the part that fits looks like the supported request.
  std::string fits = "GET /" + std::string(33, 'a') + " HTTP/1.1";
  assert(fits.size() == 47 && run(fits + "\r\n\r\n").route == StatusRoute::NotFound);
  assert(run(fits + "x\r\n\r\n").route == StatusRoute::BadRequest);
  assert(run("GET /status HTTP/1.1" + std::string(28, ' ') + "\r\n\r\n").route == StatusRoute::BadRequest);
  assert(run("GET /" + std::string(200, 'a') + " HTTP/1.1\r\n\r\n").route == StatusRoute::BadRequest);

  // Long headers do not change the route, and an unfinished request waits.
  Outcome longHeader = run("GET /status HTTP/1.1\r\nX: " + std::string(300, 'h') + "\r\n\r\n");
  assert(longHeader.feed == StatusFeed::Complete && longHeader.route == StatusRoute::Status);
  assert(run("GET /status HTTP/1.1\r\nHost: sensor\r\n").feed == StatusFeed::NeedMore);

  // The byte cap: exactly 512 bytes is accepted, the 513th is refused.
  std::string head = "GET /status HTTP/1.1\r\nX: ";
  std::string exact = head + std::string(STATUS_REQUEST_MAX_BYTES - head.size() - 4, 'h') + "\r\n\r\n";
  assert(exact.size() == STATUS_REQUEST_MAX_BYTES);
  assert(run(exact).feed == StatusFeed::Complete);
  std::string over = head + std::string(STATUS_REQUEST_MAX_BYTES, 'h') + "\r\n\r\n";
  Outcome refused = run(over);
  assert(refused.feed == StatusFeed::TooLarge);
  assert(refused.consumed == STATUS_REQUEST_MAX_BYTES + 1);

  // The body fits the device buffer at every field's largest value.
  char body[STATUS_BODY_MAX_BYTES];
  for (const StatusSnapshot& snapshot : {typical(), largest(), distinct()}) {
    int length = formatStatusJson(body, sizeof(body), snapshot);
    assert(length > 0 && static_cast<size_t>(length) < sizeof(body));
    assert(body[0] == '{' && body[length - 2] == '}' && body[length - 1] == '\n');
    assert(body[length] == '\0');
    std::cout << "JSON " << body;
  }
  int largestLength = formatStatusJson(body, sizeof(body), largest());

  // A buffer one byte too small is reported, never silently truncated.
  char tight[STATUS_BODY_MAX_BYTES];
  assert(formatStatusJson(tight, static_cast<size_t>(largestLength), largest()) == -1);
  assert(formatStatusJson(tight, static_cast<size_t>(largestLength) + 1, largest()) == largestLength);
  assert(formatStatusJson(tight, 0, largest()) == -1);

  // Over-long labels are cut, so the body still fits the device buffer.
  std::string longLabel(400, 'v');
  StatusSnapshot padded = largest();
  padded.firmware = longLabel.c_str();
  padded.wifiProfile = longLabel.c_str();
  int paddedLength = formatStatusJson(body, sizeof(body), padded);
  assert(paddedLength > 0 && static_cast<size_t>(paddedLength) < sizeof(body));
  std::cout << "PADDED " << paddedLength << " of " << STATUS_BODY_MAX_BYTES << "\n";

  std::cout << "LARGEST " << largestLength << " of " << STATUS_BODY_MAX_BYTES << "\n";
  std::cout << "PASS request reader, routing, byte cap and status body\n";
}
