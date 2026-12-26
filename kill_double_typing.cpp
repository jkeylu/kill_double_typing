// Based on alterkeys.c (osxbook.com) and SF-Zhou's MacBook keyboard filter.
// https://sf-zhou.github.io/productivity/solve_macbook_typing_double.html
// 2024-10-20 modified by jKey Lu (https://github.com/jkeylu)

#include <ApplicationServices/ApplicationServices.h>
#include <dispatch/dispatch.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>

// Physical key labels from RUI. For duplicate labels the CLI uses the first code.
constexpr const char* key_names[] = {
    /*   0 */ "a", "s", "d", "f", "h", "g", "z", "x",
    /*   8 */ "c", "v", nullptr, "b", "q", "w", "e", "r",
    /*  16 */ "y", "t", "1", "2", "3", "4", "6", "5",
    /*  24 */ "=", "9", "7", "-", "8", "0", "]", "o",
    /*  32 */ "u", "[", "i", "p", "RETURN", "l", "j", "'",
    /*  40 */ "k", ";", "\\", ",", "/", "n", "m", ".",
    /*  48 */ "TAB", "SPACE", "`", "DELETE", "ENTER", "ESCAPE", nullptr, nullptr,
    /*  56 */ nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    /*  64 */ nullptr, ".", nullptr, "*", nullptr, "+", nullptr, "CLEAR",
    /*  72 */ nullptr, nullptr, nullptr, "/", "ENTER", nullptr, "-", nullptr,
    /*  80 */ nullptr, "=", "0", "1", "2", "3", "4", "5",
    /*  88 */ "6", "7", nullptr, "8", "9", nullptr, nullptr, nullptr,
    /*  96 */ "F5", "F6", "F7", "F3", "F8", "F9", nullptr, "F11",
    /* 104 */ nullptr, "F13", nullptr, "F14", nullptr, "F10", nullptr, "F12",
    /* 112 */ nullptr, "F15", "HELP", "HOME", "PGUP", "DELETE", "F4", "END",
    /* 120 */ "F2", "PGDN", "F1", "LEFT", "RIGHT", "DOWN", "UP",
};
constexpr size_t key_count = sizeof(key_names) / sizeof(key_names[0]);
constexpr uint64_t NS_PER_MS = 1000000;
constexpr uint64_t DEFAULT_DELAY_NS = 40 * NS_PER_MS;
constexpr uint64_t NO_TIME = UINT64_MAX;

const char* key_name(CGKeyCode key) {
  return key < key_count && key_names[key] ? key_names[key] : "Unknown key";
}

CGKeyCode parse_key(const std::string& name) {
  for (CGKeyCode key = 0; key < key_count; ++key)
    if (key_names[key] && name == key_names[key]) return key;
  throw std::invalid_argument("Unknown key: " + name);
}

std::string timestamp(std::time_t time = std::time(nullptr)) {
  std::tm local{};
  char buffer[32]{};
  localtime_r(&time, &local);
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
  return buffer;
}

struct Config {
  bool all_keys = false;
  int diagnose_seconds = 0;
  uint64_t default_ns = DEFAULT_DELAY_NS;
  std::array<uint64_t, key_count> overrides;

  Config() { overrides.fill(NO_TIME); }

  uint64_t threshold(CGKeyCode key) const {
    if (key < key_count && overrides[key] != NO_TIME) return overrides[key];
    return all_keys ? default_ns : NO_TIME;
  }
};

long long parse_integer(const std::string& value, long long min, long long max) {
  try {
    size_t end;
    long long number = std::stoll(value, &end);
    if (end == value.size() && number >= min && number <= max) return number;
  } catch (const std::logic_error&) {
    // stoll rejects empty, nonnumeric and out-of-range inputs.
  }
  throw std::invalid_argument("Invalid integer: " + value);
}

uint64_t parse_delay(const std::string& value) {
  auto ms = parse_integer(value, LLONG_MIN, UINT64_MAX / NS_PER_MS);
  return ms > 0 ? static_cast<uint64_t>(ms) * NS_PER_MS : 0;
}

Config parse_config(int argc, const char* const argv[]) {
  Config config;
  if (argc == 1)
    throw std::invalid_argument(std::string("Usage: ") + argv[0] +
        " [--delay-all-keys] [--default-delay-duration ms] [--delay-key key[:ms]] [--diagnose-seconds seconds]");
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--delay-all-keys") {
      config.all_keys = true;
      continue;
    }
    if (arg != "--delay-key" && arg != "--default-delay-duration" && arg != "--diagnose-seconds")
      throw std::invalid_argument("Unknown option: " + arg);
    if (++i == argc) throw std::invalid_argument("Missing value for " + arg);
    std::string value = argv[i];
    if (arg == "--delay-key") {
      auto colon = value.find(':');
      auto key = parse_key(value.substr(0, colon));
      config.overrides[key] = colon == std::string::npos ? 0 : parse_delay(value.substr(colon + 1));
    } else if (arg == "--default-delay-duration") {
      config.default_ns = parse_delay(value);
    } else {
      config.diagnose_seconds = static_cast<int>(parse_integer(value, 1, INT_MAX));
    }
  }
  if (!config.all_keys && std::all_of(config.overrides.begin(), config.overrides.end(),
                                     [](uint64_t ns) { return ns == NO_TIME; }))
    throw std::invalid_argument("Select keys with --delay-key or --delay-all-keys");
  // Bare keys and nonpositive per-key delays inherit the final default.
  for (auto& ns : config.overrides)
    if (ns == 0) ns = config.default_ns;
  return config;
}

void print_config(const Config& config) {
  std::cout << "/**\n * " << timestamp()
            << "\n * delay_all_keys = " << config.all_keys
            << "\n * default_delay_duration = " << config.default_ns / NS_PER_MS << "ms"
            << "\n * diagnose_seconds = " << config.diagnose_seconds << '\n';
  for (CGKeyCode key = 0; key < key_count; ++key)
    if (config.overrides[key] != NO_TIME)
      std::cout << " * delay_key = " << key_name(key) << ':' << config.overrides[key] / NS_PER_MS << "ms\n";
  std::cout << " */" << std::endl;
}

enum class Phase { Unknown, Released, Allowed, Suppressed };
enum class Reason {
  Press, ReleaseBounce, PressBounce, Repeat, RepeatPromoted,
  Release, SuppressedRelease, UntrackedRelease, DuplicateRelease, StableRepress
};
const char* reason_name(Reason reason) {
  static const char* names[] = {
    "press", "release_bounce", "press_bounce", "autorepeat", "autorepeat_promoted_to_down",
    "release", "suppressed_press_release", "untracked_release", "duplicate_release", "stable_repress"
  };
  return names[static_cast<unsigned>(reason)];
}
struct KeyEvent {
  uint64_t time;
  CGKeyCode key;
  bool down;
  bool repeat;
};
struct Decision {
  bool allow = true;
  bool promote = false;
  bool clock_reset = false;
  Reason reason = Reason::Press;
  uint64_t since_event = NO_TIME, since_down = NO_TIME, since_up = NO_TIME;
};
class Debouncer {
 public:
  Decision process(const KeyEvent& event, uint64_t threshold) {
    State& state = event.key < key_count ? states_[event.key] : extra_states_[event.key];
    Decision result;
    const auto last = state.phase == Phase::Released ? state.up : state.down;
    if (last != NO_TIME && event.time < last) {
      state = State();
      result.clock_reset = true;
    } else {
      result.since_event = gap(event.time, last);
    }
    result.since_down = gap(event.time, state.down);
    result.since_up = gap(event.time, state.up);
    const bool was_down = state.phase == Phase::Allowed || state.phase == Phase::Suppressed;
    if (!event.down) {
      // Unknown releases pass to clear a key held before startup or a reset.
      result.allow = state.phase == Phase::Allowed || state.phase == Phase::Unknown;
      result.reason = state.phase == Phase::Allowed ? Reason::Release
          : state.phase == Phase::Suppressed ? Reason::SuppressedRelease
          : state.phase == Phase::Unknown ? Reason::UntrackedRelease : Reason::DuplicateRelease;
      // Duplicate ups and brief suppressed down/up pairs restart the gap
      // without replacing the previous hold. Measure the pair from the last up.
      const bool brief_bounce = state.phase == Phase::Suppressed && result.since_up <= threshold / 4;
      if (was_down && !brief_bounce) state.hold = result.since_down;
      state.phase = Phase::Released;
      state.up = event.time;
    } else {
      if (event.repeat) {
        result.promote = state.phase != Phase::Allowed;
        result.reason = result.promote ? Reason::RepeatPromoted : Reason::Repeat;
        state.phase = Phase::Allowed;
      } else if (was_down && result.since_down < threshold) {
        result.allow = false;
        result.reason = Reason::PressBounce;
        // Preserve Allowed: an extra down must not swallow the real release.
      } else if (result.since_up < threshold) {
        result.allow = result.since_up >= required_gap(threshold, state.hold);
        result.reason = result.allow ? Reason::StableRepress : Reason::ReleaseBounce;
        state.phase = result.allow ? Phase::Allowed : Phase::Suppressed;
      } else {
        state.phase = Phase::Allowed;
      }
      // Rolling window, including dropped downs, prevents long bursts leaking.
      state.down = event.time;
    }
    return result;
  }
  void reset() {
    states_.fill(State{});
    extra_states_.clear();
  }

 private:
  struct State {
    Phase phase = Phase::Unknown;
    uint64_t down = NO_TIME, up = NO_TIME, hold = 0;
  };
  static uint64_t required_gap(uint64_t threshold, uint64_t hold) {
    const auto floor = std::max(DEFAULT_DELAY_NS, threshold - threshold / 4);
    if (threshold <= floor || hold <= floor) return threshold;
    // Each extra unit of hold shortens the gap by one, down to the floor.
    return threshold - (std::min(hold, threshold) - floor);
  }
  static uint64_t gap(uint64_t now, uint64_t before) {
    return before == NO_TIME ? NO_TIME : now - before;
  }
  std::array<State, key_count> states_;
  std::unordered_map<CGKeyCode, State> extra_states_;
};

enum class LogKind : uint8_t { Key, Recovered, RecoveryFailed, DisabledByUser };
struct LogRecord {
  LogKind kind = LogKind::Key;
  bool diagnostic = false;
  unsigned retry_seconds = 0;
  KeyEvent event{};
  Decision decision;
  uint64_t threshold = 0;
};

// One event-loop producer, one logging consumer. Exactly 4096 usable slots;
// a full queue drops logs, never waits for slow disk/terminal output.
class LogQueue {
 public:
  static constexpr size_t capacity = 4096;
  bool push(const LogRecord& record) {
    size_t write = write_.load(std::memory_order_relaxed);
    size_t next = (write + 1) % records_.size();
    if (next == read_.load(std::memory_order_acquire)) return false;
    records_[write] = record;
    write_.store(next, std::memory_order_release);
    return true;
  }
  bool pop(LogRecord& record) {
    size_t read = read_.load(std::memory_order_relaxed);
    if (read == write_.load(std::memory_order_acquire)) return false;
    record = records_[read];
    read_.store((read + 1) % records_.size(), std::memory_order_release);
    return true;
  }
 private:
  std::array<LogRecord, capacity + 1> records_;
  alignas(64) std::atomic<size_t> write_{0};
  alignas(64) std::atomic<size_t> read_{0};
};

class AsyncLogger {
 public:
  using Clock = std::chrono::steady_clock;
  explicit AsyncLogger(std::ostream& output, int seconds,
                       std::chrono::milliseconds summary_interval = std::chrono::minutes(1))
      : output_(output), seconds_(seconds), deadline_(Clock::now() + std::chrono::seconds(seconds)),
        summary_interval_(summary_interval), worker_(&AsyncLogger::run, this) {}
  ~AsyncLogger() {
    stop();
    dispatch_release(wake_);
  }
  void stop() {
    if (!worker_.joinable()) return;
    stopping_.store(true, std::memory_order_release);
    notify();
    worker_.join();
  }
  bool diagnosing(Clock::time_point now) const { return seconds_ > 0 && now < deadline_; }
  void key(const KeyEvent& event, const Decision& decision, uint64_t threshold) {
    bool diagnostic = seconds_ > 0 && diagnosing(Clock::now());
    if (!diagnostic && decision.allow && !decision.clock_reset) return;
    LogRecord record;
    record.event = event;
    record.decision = decision;
    record.threshold = threshold;
    record.diagnostic = diagnostic;
    submit(record);
  }
  void lifecycle(LogKind kind, unsigned retry_seconds = 0) {
    LogRecord record;
    record.kind = kind;
    record.retry_seconds = retry_seconds;
    submit(record);
  }
  uint64_t dropped_records() const { return dropped_.load(std::memory_order_relaxed); }
  uint64_t dropped_diagnostics() const { return dropped_diagnostic_.load(std::memory_order_relaxed); }

 private:
  struct Counts { uint64_t down = 0, up = 0; };
  void notify() {
    // Coalesce bursts, including overflow notices, without locking the producer.
    if (!pending_.exchange(true, std::memory_order_release)) dispatch_semaphore_signal(wake_);
  }
  void submit(const LogRecord& record) {
    if (!queue_.push(record)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      if (record.diagnostic) dropped_diagnostic_.fetch_add(1, std::memory_order_relaxed);
    }
    notify();
  }
  void prefix() {
    dirty_ = true;
    output_ << timestamp() << " - ";
  }
  void interval(const char* name, uint64_t value) {
    output_ << ' ' << name << '=';
    if (value == NO_TIME) output_ << "none";
    else output_ << value;
  }
  void consume(const LogRecord& record) {
    if (record.kind != LogKind::Key) {
      prefix();
      if (record.kind == LogKind::DisabledByUser) {
        output_ << "tap_disabled_by_user auto_reenable=0 state_reset=1\n";
      } else {
        output_ << "tap_timeout recovered=" << (record.kind == LogKind::Recovered) << " state_reset=1";
        if (record.retry_seconds) output_ << " retry_seconds=" << record.retry_seconds;
        else if (record.kind == LogKind::RecoveryFailed) output_ << " exiting=1";
        output_ << '\n';
      }
      return;
    }
    if (!record.decision.allow) {
      Counts& count = counts_[record.event.key];
      if (record.event.down) ++count.down;
      else ++count.up;
    }
    if (!record.diagnostic && !record.decision.clock_reset) return;
    prefix();
    output_ << (record.diagnostic ? "diagnostic" : "clock_reset")
            << " keycode=" << record.event.key << " type=" << (record.event.down ? "down" : "up")
            << " event_ns=" << record.event.time << " autorepeat=" << record.event.repeat
            << " action=" << (record.decision.promote ? "promote_down" : record.decision.allow ? "pass" : "drop")
            << " reason=" << reason_name(record.decision.reason)
            << " threshold_ns=" << record.threshold << " clock_reset=" << record.decision.clock_reset;
    interval("since_event_ns", record.decision.since_event);
    interval("since_down_ns", record.decision.since_down);
    interval("since_up_ns", record.decision.since_up);
    output_ << '\n';
  }
  void summary() {
    const std::time_t until = std::time(nullptr);
    if (counts_.empty()) {
      summary_since_ = until;
      return;
    }
    dirty_ = true;
    const auto start_time = timestamp(summary_since_);
    const auto end_time = timestamp(until);
    for (const auto& entry : counts_) {
      output_ << end_time
              << " - summary since=\"" << start_time
              << "\" keycode=" << entry.first << " char=" << key_name(entry.first)
              << " blocked_down=" << entry.second.down
              << " blocked_up=" << entry.second.up << '\n';
    }
    counts_.clear();
    summary_since_ = until;
  }
  void run() {
    if (seconds_ > 0) {
      prefix();
      output_ << "diagnostic_started duration_seconds=" << seconds_ << '\n';
    }
    auto next_summary = Clock::now() + summary_interval_;
    bool diagnostic_ended = seconds_ == 0;
    uint64_t reported_drops = 0, reported_diagnostic_drops = 0;
    for (;;) {
      // The producer stops before stop(). Read this before draining so all
      // records published by the producer are included in the final drain.
      bool stopping = stopping_.load(std::memory_order_acquire);
      LogRecord record;
      for (size_t i = 0; i < LogQueue::capacity && queue_.pop(record); ++i) consume(record);
      auto now = Clock::now();
      if (!diagnostic_ended && !diagnosing(now)) {
        prefix();
        output_ << "diagnostic_ended filtering_continues=1\n";
        diagnostic_ended = true;
      }
      if (now >= next_summary || stopping) {
        summary();
        next_summary = now + summary_interval_;
      }
      uint64_t drops = dropped_records(), diagnostic_drops = dropped_diagnostics();
      if (drops != reported_drops || diagnostic_drops != reported_diagnostic_drops) {
        prefix();
        output_ << "log_queue_overflow total_dropped=" << drops
                << " diagnostic_dropped=" << diagnostic_drops << " summaries_may_be_incomplete=1\n";
        reported_drops = drops;
        reported_diagnostic_drops = diagnostic_drops;
      }
      if (dirty_) {
        output_.flush();
        dirty_ = false;
      }
      if (stopping) break;
      auto until = diagnostic_ended ? next_summary : std::min(next_summary, deadline_);
      auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(until - Clock::now()).count();
      if (ns > 0 && dispatch_semaphore_wait(wake_, dispatch_time(DISPATCH_TIME_NOW, ns)) == 0) {
        // Clear before draining so concurrent submissions signal the next batch.
        pending_.exchange(false, std::memory_order_acquire);
      }
    }
  }

  std::ostream& output_;
  int seconds_;
  Clock::time_point deadline_;
  std::chrono::milliseconds summary_interval_;
  LogQueue queue_;
  dispatch_semaphore_t wake_ = dispatch_semaphore_create(0);
  std::atomic<bool> pending_{false};
  std::atomic<uint64_t> dropped_{0}, dropped_diagnostic_{0};
  std::atomic<bool> stopping_{false};
  bool dirty_ = false; // Consumer only.
  std::unordered_map<CGKeyCode, Counts> counts_;  // Only touched by the worker.
  std::time_t summary_since_ = std::time(nullptr); // Shared interval for all keys; worker only.
  std::thread worker_;  // All worker-accessed fields must precede this member.
};

struct Runtime {
  Config config;
  CFMachPortRef tap = nullptr;
  Debouncer filter;
  AsyncLogger* logger = nullptr;
  CFRunLoopTimerRef retry = nullptr;
  unsigned retries = 0;
  bool failed = false;

  ~Runtime() { cancel_retry(); }
  void cancel_retry() {
    if (retry) {
      CFRunLoopTimerInvalidate(retry);
      CFRelease(retry);
      retry = nullptr;
    }
    retries = 0;
  }

  // Keep at most one retry on the event loop.
  void recover() {
    if (retry || failed) return;
    filter.reset();
    CGEventTapEnable(tap, true);
    if (CGEventTapIsEnabled(tap)) {
      retries = 0;
      logger->lifecycle(LogKind::Recovered);
      return;
    }
    if (retries < 3) {
      unsigned delay = 1u << retries++;  // 1, 2, 4 seconds
      CFRunLoopTimerContext context{0, this, nullptr, nullptr, nullptr};
      retry = CFRunLoopTimerCreate(nullptr, CFAbsoluteTimeGetCurrent() + delay, 0, 0, 0,
          [](CFRunLoopTimerRef timer, void* info) {
            Runtime& runtime = *static_cast<Runtime*>(info);
            runtime.retry = nullptr;
            CFRelease(timer);
            runtime.recover();
          }, &context);
      if (retry) {
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), retry, kCFRunLoopCommonModes);
        logger->lifecycle(LogKind::RecoveryFailed, delay);
        return;
      }
    }
    failed = true;
    logger->lifecycle(LogKind::RecoveryFailed);
    CFRunLoopStop(CFRunLoopGetCurrent());  // Exit so launchd can restart the service.
  }
};

// This callback will be invoked every time there is a keystroke.
CGEventRef myCGEventCallback(CGEventTapProxy, CGEventType type, CGEventRef event, void *refcon) {
  Runtime& runtime = *static_cast<Runtime*>(refcon);
  if (type == kCGEventTapDisabledByTimeout) {
    runtime.recover();
    return event;
  }
  if (type == kCGEventTapDisabledByUserInput) {
    runtime.cancel_retry();
    runtime.filter.reset();
    runtime.logger->lifecycle(LogKind::DisabledByUser);
    return event;
  }
  if (type != kCGEventKeyDown && type != kCGEventKeyUp) return event;
  CGKeyCode keycode = static_cast<CGKeyCode>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
  uint64_t threshold = runtime.config.threshold(keycode);
  if (threshold == NO_TIME) return event;
  KeyEvent key{CGEventGetTimestamp(event), keycode, type == kCGEventKeyDown,
              CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) != 0};
  Decision decision = runtime.filter.process(key, threshold);
  if (decision.promote) CGEventSetIntegerValueField(event, kCGKeyboardEventAutorepeat, 0);
  runtime.logger->key(key, decision, threshold);
  return decision.allow ? event : nullptr;
}

#ifndef KILL_DOUBLE_TYPING_TEST
int main(int argc, char* argv[]) {
  Runtime runtime;
  try {
    runtime.config = parse_config(argc, argv);
  } catch (const std::invalid_argument& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  print_config(runtime.config);
  CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp);
  runtime.tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
      kCGEventTapOptionDefault, mask, myCGEventCallback, &runtime);
  if (!runtime.tap) {
    std::cerr << "failed to create event tap\n";
    return 1;
  }
  CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, runtime.tap, 0);
  if (!source) {
    std::cerr << "failed to create event tap run loop source\n";
    CFRelease(runtime.tap);
    return 1;
  }
  AsyncLogger logger(std::cout, runtime.config.diagnose_seconds);
  runtime.logger = &logger;
  CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
  CGEventTapEnable(runtime.tap, true);
  CFRunLoopRun();
  CGEventTapEnable(runtime.tap, false);
  CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
  CFRelease(source);
  CFRelease(runtime.tap);
  return runtime.failed ? 1 : 0;
}
#endif
