// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "lvgl.h"

namespace XrDap
{

class St7735Display;

/// 四页自动轮播状态仪表盘。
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
  static void OnUpdateTimer(lv_timer_t* timer);
  static void OnBootTimer(lv_timer_t* timer);

  void Run();
  void BuildUi();
  void ShowPage(uint8_t index);
  lv_obj_t* CreatePage(const char* title, uint32_t color, const char* page_number,
                       uint32_t header_text_color);
  lv_obj_t* AddCard(lv_obj_t* parent, int x, int y, int width, int height,
                    uint32_t fill, uint32_t border);
  lv_obj_t* AddLabel(lv_obj_t* parent, int x, int y, const char* text, uint32_t color,
                     const lv_font_t* font = nullptr);
  void UpdateData();
  void UpdateFirmwarePage();

  St7735Display& display_;
  int core_ = 0;
  bool started_ = false;
  uint8_t page_ = 0;
  lv_display_t* display_driver_ = nullptr;
  lv_obj_t* boot_screen_ = nullptr;
  lv_obj_t* boot_gif_ = nullptr;
  lv_obj_t* pages_[5] = {};
  lv_obj_t* heap_label_ = nullptr;
  lv_obj_t* psram_label_ = nullptr;
  lv_obj_t* uptime_label_ = nullptr;
  lv_obj_t* wifi_label_ = nullptr;
  lv_obj_t* battery_label_ = nullptr;
  lv_obj_t* battery_bar_ = nullptr;
  lv_obj_t* update_mode_label_ = nullptr;
  lv_obj_t* update_percent_label_ = nullptr;
  lv_obj_t* update_phase_label_ = nullptr;
  lv_obj_t* update_bytes_label_ = nullptr;
  lv_obj_t* update_bar_ = nullptr;
  lv_timer_t* page_timer_ = nullptr;
  lv_timer_t* data_timer_ = nullptr;
  lv_timer_t* update_timer_ = nullptr;
  lv_timer_t* boot_timer_ = nullptr;
  bool update_page_visible_ = false;
  uint32_t update_generation_ = 0;
  uint32_t update_release_ms_ = 0;
  uint32_t update_bar_color_ = 0;
  // 单块全屏缓冲让换页动画尽量一次刷新完成，同时把额外内部 RAM 控制在 25.6 KiB。
  alignas(64) uint8_t draw_buffer_[160 * 80 * sizeof(uint16_t)] = {};
};

}  // namespace XrDap
