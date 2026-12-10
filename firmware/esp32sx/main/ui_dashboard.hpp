// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "lvgl.h"

namespace XrDap
{

class St7735Display;

/// 三页自动轮播状态仪表盘。
class UiDashboard
{
 public:
  explicit UiDashboard(St7735Display& display);
  bool Start(int core);

 private:
  static void TaskEntry(void* arg);
  static void Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels);
  static void OnPageTimer(lv_timer_t* timer);
  static void OnDataTimer(lv_timer_t* timer);

  void Run();
  void BuildUi();
  lv_obj_t* CreatePage(const char* title, uint32_t color, const char* page_number);
  lv_obj_t* AddCard(lv_obj_t* parent, int x, int y, int width, int height);
  lv_obj_t* AddLabel(lv_obj_t* parent, int x, int y, const char* text, uint32_t color,
                     const lv_font_t* font = nullptr);
  void UpdateData();

  St7735Display& display_;
  int core_ = 0;
  bool started_ = false;
  uint8_t page_ = 0;
  lv_display_t* display_driver_ = nullptr;
  lv_obj_t* pages_[4] = {};
  lv_obj_t* heap_label_ = nullptr;
  lv_obj_t* psram_label_ = nullptr;
  lv_obj_t* uptime_label_ = nullptr;
  lv_obj_t* wifi_label_ = nullptr;
  lv_obj_t* battery_label_ = nullptr;
  lv_obj_t* battery_bar_ = nullptr;
  lv_timer_t* page_timer_ = nullptr;
  lv_timer_t* data_timer_ = nullptr;
  alignas(64) uint8_t draw_buffer_1_[160 * 8 * sizeof(uint16_t)] = {};
  alignas(64) uint8_t draw_buffer_2_[160 * 8 * sizeof(uint16_t)] = {};
};

}  // namespace XrDap
