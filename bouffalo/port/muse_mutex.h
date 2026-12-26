#pragma once
extern "C" {
#include "FreeRTOS.h"
#include "semphr.h"
}
class MuseMutex {
 public:
  MuseMutex() : handle_(xSemaphoreCreateMutex()) { configASSERT(handle_); }
  ~MuseMutex() { vSemaphoreDelete(handle_); }
  void lock() { xSemaphoreTake(handle_, portMAX_DELAY); }
  void unlock() { xSemaphoreGive(handle_); }
 private: SemaphoreHandle_t handle_;
};
class MuseLock {
 public:
  explicit MuseLock(MuseMutex &m) : m_(m) { m_.lock(); }
  ~MuseLock() { m_.unlock(); }
 private: MuseMutex &m_;
};
