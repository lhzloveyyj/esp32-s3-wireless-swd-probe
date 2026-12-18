// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "config.hpp"
#include "lvgl.h"

namespace XrDap
{

class St7789Display;
class Cst816dTouch;

/// 四页自动轮播状态仪表盘。
class UiDashboard
{
 public:
  UiDashboard(St7789Display& display, Cst816dTouch& touch);
  bool Start(int core);

 private:
  static void TaskEntry(void* arg);
  static void Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels);
  static void OnDataTimer(lv_timer_t* timer);
  static void OnUpdateTimer(lv_timer_t* timer);
  static void OnTouchTimer(lv_timer_t* timer);
  static void OnBootTimer(lv_timer_t* timer);

  void Run();
  void BuildUi();
  void ShowPage(uint8_t index);
  lv_obj_t* CreatePage(const char* title, uint8_t page_index);
  lv_obj_t* AddCard(lv_obj_t* parent, int x, int y, int width, int height,
                    bool primary = false);
  lv_obj_t* AddLabel(lv_obj_t* parent, int x, int y, const char* text, uint32_t color,
                     const lv_font_t* font = nullptr);
  void UpdateData();
  void UpdateFirmwarePage();
  void NavigatePage(int delta);

  St7789Display& display_;
  Cst816dTouch& touch_;
  int core_ = 0;
  bool started_ = false;
  uint8_t page_ = 0;
  lv_display_t* display_driver_ = nullptr;
  lv_obj_t* boot_screen_ = nullptr;
  lv_obj_t* boot_gif_ = nullptr;
  lv_obj_t* pages_[5] = {};
  lv_obj_t* heap_label_ = nullptr;
  lv_obj_t* psram_label_ = nullptr;
  lv_obj_t* flash_label_ = nullptr;
  lv_obj_t* wifi_label_ = nullptr;
  lv_obj_t* voltage_label_ = nullptr;
  lv_obj_t* update_mode_label_ = nullptr;
  lv_obj_t* update_percent_label_ = nullptr;
  lv_obj_t* update_phase_label_ = nullptr;
  lv_obj_t* update_bytes_label_ = nullptr;
  lv_obj_t* update_bar_ = nullptr;
  lv_timer_t* data_timer_ = nullptr;
  lv_timer_t* update_timer_ = nullptr;
  lv_timer_t* touch_timer_ = nullptr;
  lv_timer_t* boot_timer_ = nullptr;
  bool update_page_visible_ = false;
  uint32_t update_generation_ = 0;
  uint32_t update_release_ms_ = 0;
  uint32_t update_bar_color_ = 0;
  // 320x24 的分带缓冲由 LVGL 分成多次刷新，避免把 107.5 KiB 全屏缓冲放进内部 RAM。
  // A 320x24 band buffer lets LVGL flush in several strips without placing a 107.5 KiB
  // full-frame buffer in internal RAM.
  static constexpr int kDrawBufferLines = 24;
  alignas(64) uint8_t draw_buffer_[Config::kDisplayWidth * kDrawBufferLines *
                                   sizeof(uint16_t)] = {};
};

}  // namespace XrDap
