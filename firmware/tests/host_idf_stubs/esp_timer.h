#pragma once
#include <cstdint>
extern "C" int64_t esp_timer_get_time();

// Host syntax declarations only; real timing is provided by ESP-IDF.
#include "esp_err.h"
struct esp_timer;
using esp_timer_handle_t=esp_timer*;
using esp_timer_cb_t=void(*)(void*);
enum esp_timer_dispatch_t {ESP_TIMER_TASK};
struct esp_timer_create_args_t {
  esp_timer_cb_t callback;
  void* arg;
  esp_timer_dispatch_t dispatch_method;
  const char* name;
  bool skip_unhandled_events;
};
extern "C" esp_err_t esp_timer_create(const esp_timer_create_args_t*,esp_timer_handle_t*);
extern "C" esp_err_t esp_timer_start_periodic(esp_timer_handle_t,uint64_t);
extern "C" esp_err_t esp_timer_stop(esp_timer_handle_t);
extern "C" esp_err_t esp_timer_delete(esp_timer_handle_t);
