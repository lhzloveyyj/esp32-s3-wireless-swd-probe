// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "esp_lcd_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace XrDap
{

/// 240x240 ST7789，SPI2，5 线无 CS。
class St7789Display
{
 public:
  bool Start(int core);
  bool DrawBitmap(int x_start, int y_start, int x_end, int y_end, const void* pixels);
  bool FillRect(int x_start, int y_start, int x_end, int y_end, uint16_t rgb565);
  bool ShowTestPattern();
  bool IsReady() const { return ready_.load(); }

 private:
  static void TaskEntry(void* arg);
  static bool OnColorDone(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* event,
                          void* ctx);

  void Run();
  bool Init();
  void Release();

  int core_ = 0;
  bool started_ = false;
  std::atomic<bool> ready_{false};
  SemaphoreHandle_t io_mutex_ = nullptr;
  SemaphoreHandle_t flush_done_ = nullptr;
  esp_lcd_panel_io_handle_t io_ = nullptr;
  esp_lcd_panel_handle_t panel_ = nullptr;
  alignas(64) uint16_t strip_buffer_[240 * 4] = {};
};

}  // namespace XrDap
