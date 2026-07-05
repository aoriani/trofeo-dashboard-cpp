#pragma once

#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>

namespace trofeo {

// Ordered from most verbose to least verbose. The numeric order is used by the
// logger threshold check, so keep trace at 0 and off as the largest value.
enum class LogLevel {
  trace = 0,
  debug = 1,
  info = 2,
  warn = 3,
  error = 4,
  off = 5,
};

LogLevel parse_log_level(std::string_view value);
std::string_view log_level_name(LogLevel level);

// Small process-wide logger for the daemon and probe executables.
//
// It writes to stderr by default so systemd captures logs automatically. When a
// log file is configured, every line is also appended there. The class is
// mutex-protected even though the current program is mostly single-threaded,
// because helper code may later move sensor collection to a worker thread.
class Logger {
 public:
  // Meyers singleton: constructed on first use, destroyed automatically at
  // process shutdown.
  static Logger& instance();

  // Set the minimum level to print. Example: debug prints debug/info/warn/error
  // but suppresses trace.
  void set_level(LogLevel level);
  // Append logs to this path in addition to stderr.
  void set_file(const std::filesystem::path& path);

  // Cheap enough to call before constructing verbose messages if needed.
  bool enabled(LogLevel level) const;

  // source_location defaults to the call site, so wrapper functions below can
  // report the original file and line rather than log.cpp.
  void write(
      LogLevel level,
      std::string message,
      std::source_location location = std::source_location::current());

 private:
  Logger() = default;

  // Protect level_ and file_ together so a log line cannot be half-written while
  // another thread changes settings.
  mutable std::mutex mutex_;
  LogLevel level_ = LogLevel::info;
  std::optional<std::ofstream> file_;
};

// Convenience wrappers used throughout the codebase. Taking std::string by
// value lets callers pass either string literals converted at the call site or
// std::format results without keeping references alive.
void log_trace(std::string message,
               std::source_location location = std::source_location::current());
void log_debug(std::string message,
               std::source_location location = std::source_location::current());
void log_info(std::string message,
              std::source_location location = std::source_location::current());
void log_warn(std::string message,
              std::source_location location = std::source_location::current());
void log_error(std::string message,
               std::source_location location = std::source_location::current());

}  // namespace trofeo
