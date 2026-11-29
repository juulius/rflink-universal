#pragma once
extern "C" void vTaskDelay(unsigned);
using TaskFunction_t=void(*)(void*);
extern "C" int xTaskCreate(TaskFunction_t,const char*,unsigned,void*,unsigned,void*);
#ifndef pdPASS
#define pdPASS 1
#endif

// Minimum remaining stack at any point since this FreeRTOS task started.
extern "C" unsigned uxTaskGetStackHighWaterMark(void* task);

extern "C" void vTaskDelete(void*);

// Host syntax declarations for the dedicated FIFO worker. No scheduler
// or notification behavior is simulated by these declarations.
#include <cstdint>
#include "freertos/FreeRTOS.h"
using TaskHandle_t=void*;
extern "C" int xTaskNotifyGive(TaskHandle_t);
extern "C" uint32_t ulTaskNotifyTake(int,TickType_t);
