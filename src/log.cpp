#include "trofeo/log.hpp"

#include <chrono>
#include <format>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace trofeo {
namespace {

std::string timestamp() {
  // Seconds are enough precision for this service: frame intervals are measured
  // in hundreds/thousands of milliseconds, and shorter timestamps keep logs
  // readable on the small target debugging console.
  const auto now = std::chrono::system_clock::now();
  return std::format("{:%F %T}", std::chrono::floor<std::chrono::seconds>(now));
}

}  // namespace

LogLevel parse_log_level(std::string_view value) {
  // Parse text instead of numeric levels so systemd service files and manual
  // commands remain self-documenting.
  if (value == "trace") {
    return LogLevel::trace;
  }
  if (value == "debug") {
    return LogLevel::debug;
  }
  if (value == "info") {
    return LogLevel::info;
  }
  if (value == "warn" || value == "warning") {
    return LogLevel::warn;
  }
  if (value == "error") {
    return LogLevel::error;
  }
  if (value == "off") {
    return LogLevel::off;
  }
  throw std::runtime_error("unknown log level: " + std::string(value));
}

std::string_view log_level_name(LogLevel level) {
  // Fixed-width names are used in Logger::write so columns line up.
  switch (level) {
    case LogLevel::trace:
      return "trace";
    case LogLevel::debug:
      return "debug";
    case LogLevel::info:
      return "info";
    case LogLevel::warn:
      return "warn";
    case LogLevel::error:
      return "error";
    case LogLevel::off:
      return "off";
  }
  return "unknown";
}

Logger& Logger::instance() {
  // One process-wide logger is enough here. It avoids passing logger references
  // through every diagnostic tool and hardware wrapper.
  static Logger logger;
  return logger;
}

void Logger::set_level(LogLevel level) {
  // The logger can be used from the main loop and library helpers; guard the
  // level so future threaded reads do not race with setup.
  std::scoped_lock lock(mutex_);
  level_ = level;
}

void Logger::set_file(const std::filesystem::path& path) {
  // Open in append mode so restarting the daemon does not erase the previous
  // bring-up log. This is useful when USB failures happen during boot.
  std::scoped_lock lock(mutex_);
  file_.emplace(path, std::ios::app);
  if (!*file_) {
    file_.reset();
    throw std::runtime_error("failed to open log file: " + path.string());
  }
}

bool Logger::enabled(LogLevel level) const {
  // Lower enum value means more verbose. A message is enabled when it is at
  // least as important as the configured threshold.
  std::scoped_lock lock(mutex_);
  return static_cast<int>(level) >= static_cast<int>(level_) && level_ != LogLevel::off;
}

void Logger::write(LogLevel level, std::string message, std::source_location location) {
  std::scoped_lock lock(mutex_);
  if (static_cast<int>(level) < static_cast<int>(level_) || level_ == LogLevel::off) {
    return;
  }

  // source_location captures the original call site from log_info/log_debug.
  // That makes USB and sensor debugging much easier without manually typing
  // filenames into every log call.
  const auto line = std::format(
      "{} [{:>5}] {}:{} {}",
      timestamp(),
      log_level_name(level),
      std::filesystem::path(location.file_name()).filename().string(),
      location.line(),
      message);

  std::cerr << line << '\n';
  if (file_.has_value()) {
    // Flush every line because this process may be stopped while debugging USB
    // or sensor failures. Losing the last line would hide the useful clue.
    *file_ << line << '\n';
    file_->flush();
  }
}

void log_trace(std::string message, std::source_location location) {
  Logger::instance().write(LogLevel::trace, std::move(message), location);
}

void log_debug(std::string message, std::source_location location) {
  Logger::instance().write(LogLevel::debug, std::move(message), location);
}

void log_info(std::string message, std::source_location location) {
  Logger::instance().write(LogLevel::info, std::move(message), location);
}

void log_warn(std::string message, std::source_location location) {
  Logger::instance().write(LogLevel::warn, std::move(message), location);
}

void log_error(std::string message, std::source_location location) {
  Logger::instance().write(LogLevel::error, std::move(message), location);
}

}  // namespace trofeo
