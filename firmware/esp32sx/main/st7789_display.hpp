// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "config.hpp"
#include "esp_lcd_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace XrDap
{

/// 320x172 横屏 ST7789，SPI2，CS=GPIO21。
/// 320x172 landscape ST7789, SPI2, CS=GPIO21.
class St7789Display
{
 public:
  bool Start(int core);
  bool DrawBitmap(int x_start, int y_start, int x_end, int y_end, const void* pixels);
  bool FillRect(int x_start, int y_start, int x_end, int y_end, uint16_t rgb565);
  bool IsReady() const { return ready_.load(); }

 private:
  static void TaskEntry(void* arg);
  static bool OnColorDone(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* event,
                          void* ctx);

  void Run();
  bool Init();
  void Release();
  bool ResetPanel();
  bool Command(uint8_t cmd, const uint8_t* data = nullptr, size_t len = 0);
  bool SetWindow(int x_start, int y_start, int x_end, int y_end);

  int core_ = 0;
  bool started_ = false;
  std::atomic<bool> ready_{false};
  SemaphoreHandle_t io_mutex_ = nullptr;
  SemaphoreHandle_t flush_done_ = nullptr;
  esp_lcd_panel_io_handle_t io_ = nullptr;
  alignas(64) uint16_t strip_buffer_[Config::kDisplayWidth * 4] = {};
};

}  // namespace XrDap
