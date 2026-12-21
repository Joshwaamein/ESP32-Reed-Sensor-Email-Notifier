#include "../brevo/door_state.h"
#include <cassert>
#include <iostream>

int main() {
  static_assert(sizeof(DoorEvent) == 12, "Queued states must not carry an event counter");
  DoorEvent queued{125, 1700000000, true};
  assert(queued.observedAtMs == 125);
  assert(queued.observedAtUtc == 1700000000);
  assert(queued.open);

  DoorMonitor door(true, 0);
  assert(door.isOpen());
  assert(!door.update(false, 10));
  assert(!door.update(false, 59));
  assert(door.update(false, 60));
  assert(!door.isOpen());
  assert(!door.update(false, 100));

  // Contact chatter cannot manufacture additional stable transitions.
  assert(!door.update(true, 110));
  assert(!door.update(false, 120));
  assert(!door.update(true, 130));
  assert(!door.update(true, 179));
  assert(door.update(true, 180));

  // Sampling continues while the independent network loop is stalled.
  int events = 0;
  for (uint32_t now = 1000; now < 31000; now += 5) {
    bool open = ((now / 1000) % 2) != 0;
    events += door.update(open, now);
  }
  assert(events == 29);

  DoorMonitor rollover(true, UINT32_MAX - 30);
  assert(!rollover.update(false, UINT32_MAX - 20));
  assert(!rollover.update(false, 28));
  assert(rollover.update(false, 29));

  RetryGate retry(30000);
  assert(retry.ready(0));
  retry.failed(0);
  assert(!retry.ready(29999));
  assert(retry.ready(30000));
  retry.failed(60000); // The failure completed here, not when its call began.
  assert(!retry.ready(60001));
  assert(!retry.ready(89999));
  assert(retry.ready(90000));
  retry.succeeded();
  assert(retry.ready(90001));
  retry.failed(UINT32_MAX - 10000);
  assert(!retry.ready(19998));
  assert(retry.ready(19999));
  std::cout << "PASS counter-free record, debounce, chatter, simulated sampling, retry pacing and rollover\n";
}