// Offline tests: the callback reads fake event fields; no event tap is created
// and no keyboard events are posted to macOS.
#include <ApplicationServices/ApplicationServices.h>
#include <cassert>
#include <condition_variable>
#include <cstdlib>
#include <initializer_list>
#include <mutex>
#include <sstream>

struct FakeEvent {
  int64_t key;
  uint64_t time;
  int64_t repeat;
};
static int enable_calls = 0;
static bool enable_succeeds = true, tap_enabled = false;
static int64_t fake_field(CGEventRef event, CGEventField field) {
  assert(event);
  auto& fake = *reinterpret_cast<FakeEvent*>(event);
  return field == kCGKeyboardEventKeycode ? fake.key : fake.repeat;
}
static CGEventTimestamp fake_timestamp(CGEventRef event) {
  return reinterpret_cast<FakeEvent*>(event)->time;
}
static void fake_set_field(CGEventRef event, CGEventField field, int64_t value) {
  assert(field == kCGKeyboardEventAutorepeat);
  reinterpret_cast<FakeEvent*>(event)->repeat = value;
}
static void fake_enable(CFMachPortRef, bool enabled) {
  ++enable_calls;
  tap_enabled = enabled && enable_succeeds;
}
static bool fake_is_enabled(CFMachPortRef) { return tap_enabled; }

#define KILL_DOUBLE_TYPING_TEST
#define CGEventGetIntegerValueField fake_field
#define CGEventGetTimestamp fake_timestamp
#define CGEventSetIntegerValueField fake_set_field
#define CGEventTapEnable fake_enable
#define CGEventTapIsEnabled fake_is_enabled
#include "kill_double_typing.cpp"
#undef CGEventGetIntegerValueField
#undef CGEventGetTimestamp
#undef CGEventSetIntegerValueField
#undef CGEventTapEnable
#undef CGEventTapIsEnabled

static unsigned checks = 0;
#define CHECK(condition) do { \
  if (!(condition)) { \
    std::cerr << "FAIL line " << __LINE__ << ": " << #condition << '\n'; \
    std::abort(); \
  } \
  ++checks; \
} while (false)

static Decision event(Debouncer& filter, bool down, uint64_t ms,
                      bool repeat = false, CGKeyCode key = 0, uint64_t threshold_ms = 40) {
  return filter.process(KeyEvent{ms * 1000000, key, down, repeat}, threshold_ms * 1000000);
}

static void test_bounce() {
  Debouncer filter;
  CHECK(event(filter, true, 0).allow);
  CHECK(event(filter, false, 50).allow);
  CHECK(!event(filter, true, 55).allow);
  CHECK(!event(filter, false, 60).allow);
  CHECK(!event(filter, true, 95).allow); // 45 ms since valid up, 35 since suppressed up.
  CHECK(!event(filter, false, 100).allow);
  CHECK(event(filter, true, 140).allow);
  CHECK(event(filter, false, 150).allow);

  filter.reset();
  CHECK(event(filter, true, 0).allow);
  for (uint64_t t = 5; t <= 250; t += 5) CHECK(!event(filter, true, t).allow);
  CHECK(event(filter, false, 300).allow); // Extra downs did not swallow this up.
  CHECK(!event(filter, false, 301).allow);

  filter.reset();
  CHECK(event(filter, true, 0).allow);
  CHECK(event(filter, true, 40).allow); // Missing up never permanently locks a key.
  CHECK(event(filter, false, 50).allow);
  CHECK(!event(filter, true, 55).allow);
  CHECK(event(filter, true, 100).allow);
  CHECK(event(filter, false, 110).allow);
}

static void test_rapid_typing() {
  Debouncer filter;
  // Keep the same typing cadence on both sides of the old 80 ms cutoff.
  for (uint64_t hold : {71u, 75u, 79u, 80u, 90u}) {
    filter.reset();
    for (uint64_t t = 0; t < 5 * 150; t += 150) {
      auto down = event(filter, true, t, false, 45, 80);
      CHECK(down.allow && down.reason == (t ? Reason::StableRepress : Reason::Press));
      CHECK(event(filter, false, t + hold, false, 45, 80).allow);
    }
  }
  // Check the full gap, linear range and floor, including one ns before each boundary.
  const struct { uint64_t threshold, hold, required; } cases[] = {
    {30, 90, 30}, {40, 50, 40}, {50, 45, 45}, {50, 90, 40},
    {60, 45, 60}, {60, 50, 55}, {60, 60, 45},
    {80, 50, 80}, {80, 60, 80}, {80, 65, 75}, {80, 70, 70},
    {80, 75, 65}, {80, 79, 61}, {80, 80, 60}, {80, 90, 60}
  };
  for (const auto& c : cases) {
    const auto threshold = c.threshold * NS_PER_MS;
    const auto required = c.required * NS_PER_MS;
    const auto up = c.hold * NS_PER_MS;
    auto key = [&](bool down, uint64_t ns) { return filter.process({ns, 45, down, false}, threshold); };
    for (uint64_t gap : {required - 1, required, threshold - NS_PER_MS, threshold, threshold + NS_PER_MS}) {
      filter.reset();
      CHECK(key(true, 0).allow);
      CHECK(key(false, up).allow);
      const auto next = key(true, up + gap);
      CHECK(next.allow == (gap >= required));
      CHECK(next.reason == (gap < required ? Reason::ReleaseBounce :
                            gap < threshold ? Reason::StableRepress : Reason::Press));
      CHECK(key(false, up + gap + 5 * NS_PER_MS).allow == next.allow);
      CHECK(!key(true, up + gap + 5 * NS_PER_MS + threshold - 1).allow);
    }
  }
  filter.reset();
  CHECK(event(filter, false, 0, false, 45, 80).allow);
  CHECK(!event(filter, true, 70, false, 45, 80).allow); // No known hold.
  CHECK(!event(filter, false, 160, false, 45, 80).allow);
  CHECK(event(filter, true, 230, false, 45, 80).allow); // A long dropped press also counts.
  CHECK(event(filter, true, 320, true, 45, 80).allow);
  CHECK(event(filter, false, 330, false, 45, 80).allow);
  CHECK(!event(filter, true, 400, false, 45, 80).allow); // Only 10 ms since last repeat at release.

  filter.reset();
  CHECK(event(filter, true, 0, false, 0, 50).allow);
  CHECK(event(filter, false, 100, false, 0, 50).allow);
  CHECK(!event(filter, true, 139, false, 0, 50).allow); // 40 ms floor.
  CHECK(!event(filter, false, 200, false, 0, 50).allow);
  CHECK(event(filter, true, 240, false, 0, 50).allow);
}

static void test_release_noise() {
  // Noise times are relative to the first release. NO_TIME means a duplicate up.
  const struct { uint64_t threshold, hold, down, up, required; } cases[] = {
    {80, 90, NO_TIME, 1, 60}, {80, 70, NO_TIME, 1, 70},
    {80, 50, 5, 10, 80}, {80, 70, 5, 10, 70}, {80, 90, 5, 10, 60},
    {80, 90, 5, 20, 60}, {80, 90, 5, 21, 80},
    {60, 50, 5, 15, 55}, {60, 50, 5, 16, 60}
  };
  for (const auto& c : cases) {
    for (uint64_t gap : {c.required - 1, c.required, c.required + 10}) {
      Debouncer filter;
      auto key = [&](bool down, uint64_t ms) { return event(filter, down, ms, false, 45, c.threshold); };
      CHECK(key(true, 0).allow);
      CHECK(key(false, c.hold).allow);
      if (c.down != NO_TIME) CHECK(!key(true, c.hold + c.down).allow);
      const auto noise = key(false, c.hold + c.up);
      CHECK(!noise.allow);
      CHECK(noise.reason == (c.down == NO_TIME ? Reason::DuplicateRelease : Reason::SuppressedRelease));
      const auto t = c.hold + c.up + gap;
      const auto next = key(true, t);
      CHECK(next.since_event == gap * NS_PER_MS && next.since_up == next.since_event);
      CHECK(next.allow == (gap >= c.required));
      CHECK(key(false, t + 50).allow == next.allow);
    }
  }
}

static void test_repeat_and_boundaries() {
  Debouncer filter;
  CHECK(event(filter, true, 0).allow);
  CHECK(event(filter, true, 200, true).allow);
  CHECK(event(filter, true, 205, true).allow);
  CHECK(!event(filter, true, 210).allow); // Noise during a held key.
  CHECK(event(filter, false, 230).allow);
  CHECK(!event(filter, true, 235).allow);
  auto repeat = event(filter, true, 500, true);
  CHECK(repeat.allow && repeat.promote);
  repeat = event(filter, true, 530, true);
  CHECK(repeat.allow && !repeat.promote);
  CHECK(event(filter, false, 600).allow);
  filter.reset();
  CHECK(event(filter, true, 700, true).promote); // Already held at startup.

  filter.reset();
  CHECK(event(filter, true, 0, false, 0, 0).allow);
  CHECK(event(filter, false, 0, false, 0, 0).allow);
  CHECK(event(filter, true, 0, false, 0, 0).allow);
}

static void test_reset_and_timestamps() {
  Debouncer filter;
  CHECK(event(filter, true, 100).allow);
  CHECK(event(filter, false, 150).allow);
  CHECK(!event(filter, true, 155).allow);
  auto reset = event(filter, true, 90);
  CHECK(reset.allow && reset.clock_reset && reset.since_event == NO_TIME);
  CHECK(event(filter, false, 95).allow);
  reset = event(filter, false, 80);
  CHECK(reset.allow && reset.clock_reset); // Release after a reset must pass.
  filter.reset();
  CHECK(event(filter, false, 0).allow); // Key held before the listener started.

  filter.reset();
  CHECK(event(filter, true, 0, false, 0).allow);
  CHECK(event(filter, false, 50, false, 0).allow);
  CHECK(event(filter, true, 55, false, 1).allow);
  CHECK(!event(filter, true, 55, false, 0).allow);

  // All callbacks execute back-to-back, but actual event times are far apart.
  filter.reset();
  CHECK(event(filter, true, 1000).allow);
  CHECK(event(filter, false, 1050).allow);
  CHECK(event(filter, true, 1150).allow);

  // Both the last array slot and unmapped keycodes keep independent state.
  const CGKeyCode keys[] = {key_count - 1, key_count, UINT16_MAX};
  for (CGKeyCode key : keys) {
    CHECK(event(filter, true, 0, false, key).allow);
    CHECK(!event(filter, true, 1, false, key).allow);
  }
  filter.reset();
  for (CGKeyCode key : keys) CHECK(event(filter, true, 2, false, key).allow);
}

static bool callback(Runtime& runtime, FakeEvent& event, bool down) {
  return myCGEventCallback(nullptr, down ? kCGEventKeyDown : kCGEventKeyUp,
      reinterpret_cast<CGEventRef>(&event), &runtime) != nullptr;
}

static void test_callback_and_recovery() {
  std::ostringstream output;
  AsyncLogger logger(output, 120);
  Runtime runtime;
  runtime.logger = &logger;
  runtime.config.all_keys = true;
  FakeEvent key{0, 0, 0};
  CHECK(callback(runtime, key, true));
  key.time = 50000000;
  CHECK(callback(runtime, key, false));
  key.time = 55000000;
  CHECK(!callback(runtime, key, true));
  key.time = 555000000;
  key.repeat = 1;
  CHECK(callback(runtime, key, true));
  CHECK(key.repeat == 0); // First repeat becomes a real down for the receiver.
  key.time = 585000000;
  key.repeat = 1;
  CHECK(callback(runtime, key, true));
  CHECK(key.repeat == 1);

  CHECK(myCGEventCallback(nullptr, kCGEventTapDisabledByTimeout, nullptr, &runtime) == nullptr);
  CHECK(enable_calls == 1 && tap_enabled);
  key.time = 600000000;
  CHECK(callback(runtime, key, false)); // Release of a key held across the reset.
  key.repeat = 0;
  key.time = 605000000;
  CHECK(!callback(runtime, key, true));
  myCGEventCallback(nullptr, kCGEventTapDisabledByTimeout, nullptr, &runtime);
  key.time = 606000000;
  CHECK(callback(runtime, key, true)); // Suppressed state was cleared.
  int calls_before = enable_calls;
  myCGEventCallback(nullptr, kCGEventTapDisabledByUserInput, nullptr, &runtime);
  CHECK(enable_calls == calls_before);

  runtime.config.all_keys = false;
  runtime.config.overrides[45] = 80 * NS_PER_MS;
  key = FakeEvent{0, 0, 0};
  CHECK(callback(runtime, key, true));
  CHECK(callback(runtime, key, true)); // Unconfigured keys bypass filtering.
  key = FakeEvent{45, 0, 0};
  CHECK(callback(runtime, key, true));
  key.time = 10000000;
  CHECK(callback(runtime, key, false));
  key.time = 70000000;
  CHECK(!callback(runtime, key, true)); // Per-key 80ms overrides default 40ms.
  key.time = 75000000;
  CHECK(!callback(runtime, key, false));
  logger.stop();
  CHECK(output.str().find("tap_timeout recovered=1") != std::string::npos);
  CHECK(output.str().find("tap_disabled_by_user auto_reenable=0") != std::string::npos);
  CHECK(output.str().find("action=promote_down") != std::string::npos);
  CHECK(output.str().find("action=drop reason=release_bounce") != std::string::npos);
}

static void test_recovery_timer() {
  std::ostringstream output;
  AsyncLogger logger(output, 0);
  Runtime runtime;
  runtime.logger = &logger;
  auto timeout = [&] {
    myCGEventCallback(nullptr, kCGEventTapDisabledByTimeout, nullptr, &runtime);
  };
  // Exercise real run-loop timers without waiting through the backoff.
  auto fire = [&](unsigned delay) {
    CHECK(runtime.retry && !runtime.failed);
    auto left = CFRunLoopTimerGetNextFireDate(runtime.retry) - CFAbsoluteTimeGetCurrent();
    CHECK(left > delay - 0.5 && left <= delay + 0.01);
    int before = enable_calls;
    CFRunLoopTimerSetNextFireDate(runtime.retry, CFAbsoluteTimeGetCurrent());
    auto status = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    CHECK(enable_calls == before + 1);
    return status;
  };

  enable_succeeds = false;
  timeout();
  CHECK(!tap_enabled && runtime.retry);
  int calls = enable_calls;
  timeout();
  CHECK(enable_calls == calls); // No duplicate timer or immediate retry.
  fire(1);
  enable_succeeds = true;
  fire(2);
  CHECK(tap_enabled && !runtime.retry && !runtime.failed);

  enable_succeeds = false;
  timeout();
  CHECK(runtime.retry && runtime.retries == 1);
  auto pending = runtime.retry;
  CFRetain(pending);
  calls = enable_calls;
  myCGEventCallback(nullptr, kCGEventTapDisabledByUserInput, nullptr, &runtime);
  CHECK(!runtime.retry && !CFRunLoopTimerIsValid(pending) && calls == enable_calls);
  CFRelease(pending);

  timeout();
  fire(1);
  fire(2);
  CHECK(fire(4) == kCFRunLoopRunStopped);
  CHECK(runtime.failed && !runtime.retry && !tap_enabled);
  enable_succeeds = true;
  logger.stop();
  CHECK(output.str().find("tap_timeout recovered=0 state_reset=1 retry_seconds=1") != std::string::npos);
  CHECK(output.str().find("tap_timeout recovered=1") != std::string::npos);
  CHECK(output.str().find("exiting=1") != std::string::npos);
}

static void test_queue() {
  LogQueue queue;
  LogRecord record;
  for (uint64_t i = 0; i < 4096; ++i) {
    record.event.time = i;
    CHECK(queue.push(record));
  }
  CHECK(!queue.push(record));
  for (uint64_t i = 0; i < 2048; ++i) {
    CHECK(queue.pop(record) && record.event.time == i);
  }
  for (uint64_t i = 4096; i < 6144; ++i) {
    record.event.time = i;
    CHECK(queue.push(record));
  }
  for (uint64_t i = 2048; i < 6144; ++i) {
    CHECK(queue.pop(record) && record.event.time == i);
  }
  CHECK(!queue.pop(record));

  std::atomic<bool> bad_order{false};
  std::thread consumer([&] {
    LogRecord received;
    for (uint64_t i = 0; i < 100000; ++i) {
      while (!queue.pop(received)) std::this_thread::yield();
      if (received.event.time != i) bad_order.store(true);
    }
  });
  for (uint64_t i = 0; i < 100000; ++i) {
    record.event.time = i;
    while (!queue.push(record)) std::this_thread::yield();
  }
  consumer.join();
  CHECK(!bad_order.load());
}

class BlockingOutput : public std::stringbuf {
 public:
  bool wait_until_blocked() {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::seconds(5), [&] { return entered_; });
  }
  void release() {
    std::lock_guard<std::mutex> lock(mutex_);
    released_ = true;
    cv_.notify_all();
  }
 protected:
  std::streamsize xsputn(const char* text, std::streamsize size) override {
    wait();
    return std::stringbuf::xsputn(text, size);
  }
  int_type overflow(int_type ch) override {
    wait();
    return std::stringbuf::overflow(ch);
  }
 private:
  void wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    entered_ = true;
    cv_.notify_all();
    cv_.wait(lock, [&] { return released_; });
  }
  std::mutex mutex_;
  std::condition_variable cv_;
  bool entered_ = false, released_ = false;
};

static void test_blocked_output() {
  BlockingOutput buffer;
  std::ostream output(&buffer);
  AsyncLogger logger(output, 120);
  CHECK(buffer.wait_until_blocked());
  Debouncer filter;
  for (uint64_t i = 0; i < 5000; ++i) {
    KeyEvent key{i * 1000000, 0, true, false};
    auto decision = filter.process(key, 40000000);
    CHECK(decision.allow == (i == 0));
    logger.key(key, decision, 40000000);
  }
  CHECK(logger.dropped_records() == 904);
  CHECK(logger.dropped_diagnostics() == 904);
  // No producer wait, even though the logging thread is still blocked.
  logger.lifecycle(LogKind::Recovered);
  CHECK(logger.dropped_records() == 905);
  buffer.release();
  logger.stop();
  CHECK(buffer.str().find("total_dropped=905 diagnostic_dropped=904") != std::string::npos);
  CHECK(buffer.str().find("blocked_down=4095 blocked_up=0") != std::string::npos);
}

// Observe flushed output without reading the worker's stream concurrently.
class ObservedOutput : public std::stringbuf {
 public:
  bool wait_for(const std::string& text, int timeout_ms = 3000) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
      return flushes_ && flushed_.find(text) != std::string::npos;
    });
  }
 protected:
  int sync() override {
    std::lock_guard<std::mutex> lock(mutex_);
    flushed_ = str();
    ++flushes_;
    cv_.notify_all();
    return 0;
  }
 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  unsigned flushes_ = 0;
  std::string flushed_;
};

static void test_logger_wakeup() {
  ObservedOutput buffer;
  std::ostream output(&buffer);
  {
    AsyncLogger logger(output, 0);
    CHECK(!buffer.wait_for("", 250)); // No periodic flush while idle.
    logger.lifecycle(LogKind::Recovered);
    CHECK(buffer.wait_for("tap_timeout recovered=1"));
    logger.lifecycle(LogKind::DisabledByUser);
    CHECK(buffer.wait_for("tap_disabled_by_user"));
  }
  AsyncLogger logger(output, 0, std::chrono::milliseconds(50));
  Debouncer filter;
  event(filter, true, 0);
  logger.key({NS_PER_MS, 0, true, false}, event(filter, true, 1), 40 * NS_PER_MS);
  CHECK(buffer.wait_for("char=a blocked_down=1")); // Summary fires without further submissions.
}

static void test_diagnostic_expiry() {
  ObservedOutput buffer;
  std::ostream output(&buffer);
  AsyncLogger logger(output, 1);
  CHECK(logger.diagnosing(AsyncLogger::Clock::now()));
  CHECK(!logger.diagnosing(AsyncLogger::Clock::now() + std::chrono::seconds(2)));
  Debouncer filter;
  KeyEvent key{0, 1, true, false};
  logger.key(key, filter.process(key, 40000000), 40000000);
  CHECK(buffer.wait_for("diagnostic_ended filtering_continues=1"));
  CHECK(!logger.diagnosing(AsyncLogger::Clock::now()));
  key.time = 1000000;
  auto decision = filter.process(key, 40000000);
  CHECK(!decision.allow); // Filtering remains active after diagnostics end.
  logger.key(key, decision, 40000000);
  logger.stop();
  std::string text = buffer.str();
  CHECK(text.find("diagnostic keycode=1 type=down event_ns=0") != std::string::npos);
  CHECK(text.find("event_ns=1000000 ") == std::string::npos);
  CHECK(text.find("\" keycode=1 char=s blocked_down=1") != std::string::npos);
}

static void test_config() {
  auto parse = [](std::initializer_list<const char*> args) {
    return parse_config(static_cast<int>(args.size()), args.begin());
  };
  auto config = parse({"test", "--delay-key", ".", "--delay-key", "n:80",
                       "--delay-key", "x:60", "--delay-key", "x:0",
                       "--default-delay-duration", "70"});
  CHECK(config.threshold(47) == 70 * NS_PER_MS);
  CHECK(config.threshold(65) == NO_TIME); // Keypad "." has the same label.
  CHECK(config.threshold(45) == 80 * NS_PER_MS);
  CHECK(config.threshold(7) == 70 * NS_PER_MS);
  CHECK(config.threshold(UINT16_MAX) == NO_TIME);
  config = parse({"test", "--delay-all-keys", "--default-delay-duration", "0"});
  CHECK(config.threshold(UINT16_MAX) == 0); // Includes codes outside the name table.
  config = parse({"test", "--delay-key", "a:18446744073709"});
  CHECK(config.threshold(0) == 18446744073709ULL * NS_PER_MS);

  auto rejected = [&](std::initializer_list<const char*> args) {
    try {
      parse(args);
      return false;
    } catch (const std::invalid_argument&) {
      return true;
    }
  };
  CHECK(rejected({"test", "--diagnose-seconds", "120"}));
  CHECK(rejected({"test", "--default-delay-duration", "80"}));
  CHECK(parse({"test", "--delay-key", "n", "--diagnose-seconds", "120"}).threshold(45) == DEFAULT_DELAY_NS);
  CHECK(rejected({"test", "--delay-key", "missing"}));
  CHECK(rejected({"test", "--delay-key", "n:80ms"}));
  CHECK(rejected({"test", "--default-delay-duration", "18446744073710"}));
  CHECK(rejected({"test", "--default-delay-duration"}));
}

int main(int argc, char* argv[]) {
  // Lets a subprocess test invalid CLI inputs without ever opening an event tap.
  if (argc > 1 && std::string(argv[1]) == "--config") {
    try {
      print_config(parse_config(argc - 1, argv + 1));
    } catch (const std::invalid_argument& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
    return 0;
  }
  test_config();
  test_bounce();
  test_rapid_typing();
  test_release_noise();
  test_repeat_and_boundaries();
  test_reset_and_timestamps();
  test_callback_and_recovery();
  test_recovery_timer();
  test_queue();
  test_blocked_output();
  test_logger_wakeup();
  test_diagnostic_expiry();
  std::cout << "Passed 12 scenario groups (" << checks << " checks); no real keyboard events used.\n";
}
