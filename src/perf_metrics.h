#pragma once

#include <chrono>
#include <cstdint>
#include <string>

class PerfMetrics {
 public:
  static PerfMetrics& instance();

  bool enabled() const;

  void add_metadata(const std::string& key, const std::string& value);
  void record_value(const std::string& name, double value, const std::string& unit = "");
  void increment_counter(const std::string& name, int64_t delta = 1);
  void set_gauge(const std::string& name, double value, const std::string& unit = "");
  void sample_memory(const std::string& label);
  void flush_summary();

  static int64_t now_us();

 private:
  PerfMetrics();
  ~PerfMetrics();

  PerfMetrics(const PerfMetrics&) = delete;
  PerfMetrics& operator=(const PerfMetrics&) = delete;
};

class PerfScopedTimer {
 public:
  explicit PerfScopedTimer(const std::string& name, bool enabled = true);
  ~PerfScopedTimer();

  PerfScopedTimer(const PerfScopedTimer&) = delete;
  PerfScopedTimer& operator=(const PerfScopedTimer&) = delete;

 private:
  std::string name_;
  bool enabled_{false};
  std::chrono::high_resolution_clock::time_point start_;
};

