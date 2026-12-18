// SPDX-License-Identifier: Apache-2.0
#include "lvgl_port.hpp"

#include <cstddef>

#include "esp_heap_caps.h"
#include "lvgl.h"

extern "C" void* lv_malloc_core(size_t size)
{
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void lv_mem_init() {}
extern "C" void lv_mem_deinit() {}

extern "C" void* lv_realloc_core(void* data, size_t size)
{
  return heap_caps_realloc(data, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void lv_free_core(void* data) { heap_caps_free(data); }

extern "C" void lv_mem_monitor_core(lv_mem_monitor_t* monitor)
{
  if (monitor != nullptr)
  {
    *monitor = {};
    monitor->total_size = static_cast<uint32_t>(
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    monitor->free_size = monitor->total_size;
    monitor->free_biggest_size = static_cast<uint32_t>(
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
}

extern "C" lv_result_t lv_mem_test_core() { return LV_RESULT_OK; }

namespace XrDap
{

void InstallLvglMemoryPort() {}

}  // namespace XrDap
