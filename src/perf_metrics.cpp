#include "perf_metrics.h"
#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

bool env_flag_enabled(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return false;
  }

  return value[0] == '1' || value[0] == 'y' || value[0] == 'Y' || value[0] == 't' || value[0] == 'T';
}

size_t parse_size_env(const char* name, const size_t fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return fallback;
  }

  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(value, &end, 10);
  if (end == value || *end != '\0' || parsed == 0) {
    return fallback;
  }

  return static_cast<size_t>(parsed);
}

std::string csv_escape(const std::string& value) {
  bool needs_quotes = false;
  for (char c : value) {
    if (c == '"' || c == ',' || c == '\n' || c == '\r') {
      needs_quotes = true;
      break;
    }
  }

  if (!needs_quotes) {
    return value;
  }

  std::string escaped;
  escaped.reserve(value.size() + 2);
  escaped.push_back('"');
  for (char c : value) {
    if (c == '"') {
      escaped.push_back('"');
    }
    escaped.push_back(c);
  }
  escaped.push_back('"');
  return escaped;
}

bool create_directory_if_needed(const std::string& path) {
  if (path.empty()) {
    return true;
  }

#ifdef _WIN32
  if (CreateDirectoryA(path.c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS) {
    return true;
  }
  return false;
#else
  return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
#endif
}

void ensure_parent_directories(const std::string& file_path) {
  for (size_t i = 0; i < file_path.size(); ++i) {
    const char c = file_path[i];
    if (c != '/' && c != '\\') {
      continue;
    }

    if (i == 0) {
      continue;
    }
    if (i == 2 && file_path[1] == ':') {
      continue;
    }

    const std::string parent = file_path.substr(0, i);
    if (!parent.empty()) {
      create_directory_if_needed(parent);
    }
  }
}

uint64_t thread_id_hash() {
  return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

struct MemorySample {
  bool valid{false};
  uint64_t working_set_bytes{0};
  uint64_t peak_working_set_bytes{0};
  uint64_t private_bytes{0};
};

MemorySample sample_process_memory() {
  MemorySample sample;

#ifdef _WIN32
  using GetProcessMemoryInfoFn = BOOL(WINAPI*)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);

  auto load_get_process_memory_info = []() -> GetProcessMemoryInfoFn {
    HMODULE psapi = LoadLibraryA("psapi.dll");
    if (psapi == nullptr) {
      return nullptr;
    }

    union ProcCast {
      FARPROC raw;
      GetProcessMemoryInfoFn fn;
    } cast;
    cast.raw = GetProcAddress(psapi, "GetProcessMemoryInfo");
    return cast.fn;
  };

  static GetProcessMemoryInfoFn get_process_memory_info = load_get_process_memory_info();

  if (get_process_memory_info == nullptr) {
    return sample;
  }

  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  if (get_process_memory_info(GetCurrentProcess(), reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&counters), sizeof(counters)) == 0) {
    return sample;
  }

  sample.valid = true;
  sample.working_set_bytes = static_cast<uint64_t>(counters.WorkingSetSize);
  sample.peak_working_set_bytes = static_cast<uint64_t>(counters.PeakWorkingSetSize);
  sample.private_bytes = static_cast<uint64_t>(counters.PrivateUsage);
#else
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    sample.valid = true;
#ifdef __APPLE__
    sample.peak_working_set_bytes = static_cast<uint64_t>(usage.ru_maxrss);
#else
    sample.peak_working_set_bytes = static_cast<uint64_t>(usage.ru_maxrss) * 1024ULL;
#endif
  }

#ifdef __linux__
  std::ifstream statm("/proc/self/statm");
  uint64_t size_pages = 0;
  uint64_t resident_pages = 0;
  if (statm >> size_pages >> resident_pages) {
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size > 0) {
      sample.valid = true;
      sample.working_set_bytes = resident_pages * static_cast<uint64_t>(page_size);
      sample.private_bytes = size_pages * static_cast<uint64_t>(page_size);
    }
  }
#endif
#endif

  return sample;
}

struct Stat {
  uint64_t count{0};
  double sum{0.0};
  double min{std::numeric_limits<double>::max()};
  double max{std::numeric_limits<double>::lowest()};
  double last{0.0};
  std::string unit;
  std::vector<double> samples;

  void add(double value, const std::string& value_unit, const size_t max_samples) {
    count++;
    sum += value;
    min = std::min(min, value);
    max = std::max(max, value);
    last = value;
    if (!value_unit.empty() && unit.empty()) {
      unit = value_unit;
    }

    if (max_samples > 0) {
      if (samples.size() < max_samples) {
        samples.push_back(value);
      } else {
        samples[(count - 1) % max_samples] = value;
      }
    }
  }
};

double percentile(std::vector<double> samples, const double pct) {
  if (samples.empty()) {
    return 0.0;
  }

  std::sort(samples.begin(), samples.end());
  const double rank = (pct / 100.0) * static_cast<double>(samples.size() - 1);
  const size_t lo = static_cast<size_t>(std::floor(rank));
  const size_t hi = std::min(samples.size() - 1, lo + 1);
  const double t = rank - static_cast<double>(lo);
  return samples[lo] * (1.0 - t) + samples[hi] * t;
}

class PerfMetricsImpl {
 public:
  PerfMetricsImpl()
      : enabled_(std::getenv("VIDEO_COMPARE_PERF_LOG") != nullptr || env_flag_enabled("VIDEO_COMPARE_PERF_SUMMARY")),
        summary_enabled_(env_flag_enabled("VIDEO_COMPARE_PERF_SUMMARY") || std::getenv("VIDEO_COMPARE_PERF_LOG") != nullptr),
        max_samples_(parse_size_env("VIDEO_COMPARE_PERF_MAX_SAMPLES", 20000)) {
    const char* log_path = std::getenv("VIDEO_COMPARE_PERF_LOG");
    if (log_path != nullptr && log_path[0] != '\0') {
      ensure_parent_directories(log_path);
      csv_.open(log_path, std::ios::out | std::ios::trunc);
      if (csv_) {
        csv_ << "timestamp_us,type,name,value,unit,thread_id\n";
      } else {
        std::cerr << "Unable to open perf log: " << log_path << std::endl;
      }
    }
  }

  ~PerfMetricsImpl() { flush_summary(); }

  bool enabled() const { return enabled_; }

  void add_metadata(const std::string& key, const std::string& value) {
    if (!enabled_) {
      return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    metadata_[key] = value;
    write_csv_locked("metadata", key, value, "", thread_id_hash());
  }

  void record_value(const std::string& name, const double value, const std::string& unit) {
    if (!enabled_) {
      return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    stats_[name].add(value, unit, max_samples_);
    write_csv_locked("sample", name, value, unit, thread_id_hash());
  }

  void increment_counter(const std::string& name, const int64_t delta) {
    if (!enabled_) {
      return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    counters_[name] += delta;
    write_csv_locked("counter", name, static_cast<double>(counters_[name]), "count", thread_id_hash());
  }

  void set_gauge(const std::string& name, const double value, const std::string& unit) {
    if (!enabled_) {
      return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    gauges_[name] = value;
    gauge_units_[name] = unit;
    stats_[name].add(value, unit, max_samples_);
    write_csv_locked("gauge", name, value, unit, thread_id_hash());
  }

  void sample_memory(const std::string& label) {
    if (!enabled_) {
      return;
    }

    const MemorySample sample = sample_process_memory();
    if (!sample.valid) {
      increment_counter("memory.sample_failed", 1);
      return;
    }

    set_gauge("memory.working_set_bytes", static_cast<double>(sample.working_set_bytes), "bytes");
    set_gauge("memory.peak_working_set_bytes", static_cast<double>(sample.peak_working_set_bytes), "bytes");
    if (sample.private_bytes > 0) {
      set_gauge("memory.private_bytes", static_cast<double>(sample.private_bytes), "bytes");
    }
    if (!label.empty()) {
      add_metadata("memory.last_sample", label);
    }
#ifdef _WIN32
    FILETIME creation_time, exit_time, kernel_time, user_time;
    if (GetProcessTimes(GetCurrentProcess(), &creation_time, &exit_time, &kernel_time, &user_time)) {
      auto to_us = [](const FILETIME& t) { return static_cast<double>((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10.0; };
      set_gauge("process.cpu_user_us", to_us(user_time), "us");
      set_gauge("process.cpu_kernel_us", to_us(kernel_time), "us");
    }
#endif
  }

  void flush_summary() {
    if (!enabled_ || !summary_enabled_) {
      return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (summary_flushed_) {
      return;
    }
    summary_flushed_ = true;

    std::cerr << "\nPerformance summary" << std::endl;
    std::cerr << "===================" << std::endl;

    if (!metadata_.empty()) {
      std::cerr << "Metadata:" << std::endl;
      for (const auto& item : metadata_) {
        std::cerr << "  " << item.first << ": " << item.second << std::endl;
      }
    }

    if (!stats_.empty()) {
      std::cerr << "Samples:" << std::endl;
      std::cerr << std::left << std::setw(42) << "  name" << std::right << std::setw(10) << "count" << std::setw(14) << "avg" << std::setw(14) << "median" << std::setw(14) << "p95" << std::setw(14)
                << "p99" << std::setw(14) << "max" << "  unit" << std::endl;
      for (const auto& item : stats_) {
        const Stat& stat = item.second;
        const double avg = stat.count > 0 ? stat.sum / static_cast<double>(stat.count) : 0.0;
        std::cerr << std::left << std::setw(42) << ("  " + item.first) << std::right << std::setw(10) << stat.count << std::setw(14) << std::fixed << std::setprecision(2) << avg << std::setw(14)
                  << percentile(stat.samples, 50.0) << std::setw(14) << percentile(stat.samples, 95.0) << std::setw(14) << percentile(stat.samples, 99.0) << std::setw(14) << stat.max << "  " << stat.unit
                  << std::endl;
      }
    }

    if (!counters_.empty()) {
      std::cerr << "Counters:" << std::endl;
      for (const auto& item : counters_) {
        std::cerr << "  " << item.first << ": " << item.second << std::endl;
      }
    }

    if (!gauges_.empty()) {
      std::cerr << "Gauges:" << std::endl;
      for (const auto& item : gauges_) {
        const auto unit_it = gauge_units_.find(item.first);
        std::cerr << "  " << item.first << ": " << std::fixed << std::setprecision(0) << item.second;
        if (unit_it != gauge_units_.end() && !unit_it->second.empty()) {
          std::cerr << " " << unit_it->second;
        }
        std::cerr << std::endl;
      }
    }
  }

 private:
  void write_csv_locked(const std::string& type, const std::string& name, const std::string& value, const std::string& unit, const uint64_t thread_id) {
    if (!csv_) {
      return;
    }

    csv_ << PerfMetrics::now_us() << ',' << csv_escape(type) << ',' << csv_escape(name) << ',' << csv_escape(value) << ',' << csv_escape(unit) << ',' << thread_id << '\n';
  }

  void write_csv_locked(const std::string& type, const std::string& name, const double value, const std::string& unit, const uint64_t thread_id) {
    if (!csv_) {
      return;
    }

    csv_ << PerfMetrics::now_us() << ',' << csv_escape(type) << ',' << csv_escape(name) << ',' << std::setprecision(12) << value << ',' << csv_escape(unit) << ',' << thread_id << '\n';
  }

 private:
  bool enabled_{false};
  bool summary_enabled_{false};
  bool summary_flushed_{false};
  size_t max_samples_{20000};
  std::mutex mutex_;
  std::ofstream csv_;
  std::map<std::string, std::string> metadata_;
  std::map<std::string, Stat> stats_;
  std::map<std::string, int64_t> counters_;
  std::map<std::string, double> gauges_;
  std::map<std::string, std::string> gauge_units_;
};

PerfMetricsImpl& impl() {
  static PerfMetricsImpl singleton;
  return singleton;
}

}  // namespace

PerfMetrics& PerfMetrics::instance() {
  static PerfMetrics facade;
  return facade;
}

PerfMetrics::PerfMetrics() = default;

PerfMetrics::~PerfMetrics() = default;

bool PerfMetrics::enabled() const {
  return impl().enabled();
}

void PerfMetrics::add_metadata(const std::string& key, const std::string& value) {
  impl().add_metadata(key, value);
}

void PerfMetrics::record_value(const std::string& name, const double value, const std::string& unit) {
  impl().record_value(name, value, unit);
}

void PerfMetrics::increment_counter(const std::string& name, const int64_t delta) {
  impl().increment_counter(name, delta);
}

void PerfMetrics::set_gauge(const std::string& name, const double value, const std::string& unit) {
  impl().set_gauge(name, value, unit);
}

void PerfMetrics::sample_memory(const std::string& label) {
  impl().sample_memory(label);
}

void PerfMetrics::flush_summary() {
  impl().flush_summary();
}

int64_t PerfMetrics::now_us() {
  const auto now = std::chrono::high_resolution_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

PerfScopedTimer::PerfScopedTimer(const std::string& name, const bool enabled) : name_(name), enabled_(enabled && PerfMetrics::instance().enabled()), start_(std::chrono::high_resolution_clock::now()) {}

PerfScopedTimer::~PerfScopedTimer() {
  if (!enabled_) {
    return;
  }

  const auto elapsed = std::chrono::high_resolution_clock::now() - start_;
  const int64_t elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
  PerfMetrics::instance().record_value(name_, static_cast<double>(elapsed_us), "us");
}
