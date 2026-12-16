#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include "perf_metrics.h"

template <class T>
class Queue {
 protected:
  // Data
  std::queue<T> queue_;
  typename std::queue<T>::size_type size_max_;

  // Thread gubbins
  std::mutex mutex_;
  std::condition_variable full_;
  std::condition_variable empty_;

  std::atomic_bool quit_{false};
  std::atomic_bool stopped_{false};
  std::string name_;
  std::string metric_prefix_;

 public:
  explicit Queue(size_t size_max, const std::string& name = "queue");

  bool push(T&& data);
  bool push(const T& data);
  bool pop(T& data);
  bool pop_for(T& data, uint32_t timeout_ms);

  void restart();
  void stop();
  void quit();

  // The queue has stopped accepting input
  bool is_stopped();
  bool is_quit();

  // No queued items remain and no more can be pushed until restart.
  bool is_drained();

  bool is_empty();
  void empty();
  int size();

 private:
  template <typename U>
  bool push_impl(U&& data);
  void record_depth(const char* operation);
  void record_counter(const char* operation);
  void record_wait_time(const char* operation, int64_t start_us);
};

template <class T>
Queue<T>::Queue(size_t size_max, const std::string& name) : size_max_{size_max}, name_{name}, metric_prefix_{"queue." + name} {
  restart();
}

template <class T>
bool Queue<T>::push(T&& data) {
  return push_impl(std::move(data));
}

template <class T>
bool Queue<T>::push(const T& data) {
  return push_impl(data);
}

template <class T>
template <typename U>
bool Queue<T>::push_impl(U&& data) {
  const int64_t perf_start_us = PerfMetrics::instance().enabled() ? PerfMetrics::now_us() : 0;
  std::unique_lock<std::mutex> lock(mutex_);

  while (!quit_ && !stopped_) {
    if (queue_.size() < size_max_) {
      queue_.push(std::forward<U>(data));

      record_depth("push");
      record_wait_time("push_us", perf_start_us);
      empty_.notify_all();
      return true;
    }
    full_.wait(lock);
  }

  return false;
}

template <class T>
bool Queue<T>::pop(T& data) {
  const int64_t perf_start_us = PerfMetrics::instance().enabled() ? PerfMetrics::now_us() : 0;
  std::unique_lock<std::mutex> lock(mutex_);

  while (!quit_) {
    if (!queue_.empty()) {
      data = std::move(queue_.front());
      queue_.pop();

      record_depth("pop");
      record_wait_time("pop_us", perf_start_us);
      full_.notify_all();
      return true;
    }
    if (queue_.empty() && stopped_) {
      record_counter("pop_stopped");
      record_wait_time("pop_us", perf_start_us);
      return false;
    }
    empty_.wait(lock);
  }

  return false;
}

template <class T>
bool Queue<T>::pop_for(T& data, const uint32_t timeout_ms) {
  const int64_t perf_start_us = PerfMetrics::instance().enabled() ? PerfMetrics::now_us() : 0;
  std::unique_lock<std::mutex> lock(mutex_);

  const auto timeout = std::chrono::milliseconds(timeout_ms);
  while (!quit_) {
    if (!queue_.empty()) {
      data = std::move(queue_.front());
      queue_.pop();

      record_depth("pop_for");
      record_wait_time("pop_for_us", perf_start_us);
      full_.notify_all();
      return true;
    }
    if (queue_.empty() && stopped_) {
      record_counter("pop_for_stopped");
      record_wait_time("pop_for_us", perf_start_us);
      return false;
    }
    if (empty_.wait_for(lock, timeout) == std::cv_status::timeout) {
      record_counter("pop_for_timeout");
      record_wait_time("pop_for_us", perf_start_us);
      return false;
    }
  }

  return false;
}

template <class T>
void Queue<T>::restart() {
  std::unique_lock<std::mutex> lock(mutex_);

  stopped_ = false;
  record_counter("restart");
  empty_.notify_all();
  full_.notify_all();
}

template <class T>
void Queue<T>::stop() {
  std::unique_lock<std::mutex> lock(mutex_);

  stopped_ = true;
  record_counter("stop");
  empty_.notify_all();
}

template <class T>
bool Queue<T>::is_stopped() {
  return stopped_;
}

template <class T>
bool Queue<T>::is_drained() {
  std::unique_lock<std::mutex> lock(mutex_);
  return stopped_ && queue_.empty();
}

template <class T>
bool Queue<T>::is_quit() {
  return quit_;
}

template <class T>
void Queue<T>::quit() {
  std::unique_lock<std::mutex> lock(mutex_);

  quit_ = true;
  record_counter("quit");
  empty_.notify_all();
  full_.notify_all();
}

template <class T>
bool Queue<T>::is_empty() {
  return queue_.empty();
}

template <class T>
void Queue<T>::empty() {
  std::unique_lock<std::mutex> lock(mutex_);

  while (!queue_.empty()) {
    queue_.pop();
  }

  record_depth("empty");
  full_.notify_all();
}

template <class T>
int Queue<T>::size() {
  return queue_.size();
}

template <class T>
void Queue<T>::record_depth(const char* operation) {
  if (!PerfMetrics::instance().enabled()) {
    return;
  }

  PerfMetrics::instance().increment_counter(metric_prefix_ + "." + operation);
  PerfMetrics::instance().set_gauge(metric_prefix_ + ".depth", static_cast<double>(queue_.size()), "items");
}

template <class T>
void Queue<T>::record_counter(const char* operation) {
  if (!PerfMetrics::instance().enabled()) {
    return;
  }

  PerfMetrics::instance().increment_counter(metric_prefix_ + "." + operation);
}

template <class T>
void Queue<T>::record_wait_time(const char* operation, const int64_t start_us) {
  if (start_us == 0 || !PerfMetrics::instance().enabled()) {
    return;
  }

  PerfMetrics::instance().record_value(metric_prefix_ + "." + operation, static_cast<double>(PerfMetrics::now_us() - start_us), "us");
}
