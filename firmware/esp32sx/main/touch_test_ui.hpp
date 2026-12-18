// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "config.hpp"
#include "lvgl.h"

namespace XrDap
{

class Cst816dTouch;
class St7789Display;

/// 独立的 CST816D 触摸按钮测试界面。
/// Standalone CST816D touch-button test screen.
class TouchTestUi
{
 public:
  TouchTestUi(St7789Display& display, Cst816dTouch& touch);
  bool Start(int core);

 private:
  struct Button
  {
    lv_obj_t* object = nullptr;
    lv_obj_t* label = nullptr;
    lv_obj_t* count = nullptr;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    uint32_t presses = 0;
  };

  static void TaskEntry(void* arg);
  static void Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels);
  static void OnTouchTimer(lv_timer_t* timer);

  void Run();
  void BuildUi();
  void CreateButton(uint8_t index, int x, int y, const char* title);
  void SetActiveButton(int index);
  void UpdateTouch();

  St7789Display& display_;
  Cst816dTouch& touch_;
  lv_display_t* display_driver_ = nullptr;
  lv_obj_t* page_ = nullptr;
  lv_obj_t* status_label_ = nullptr;
  lv_obj_t* coordinate_label_ = nullptr;
  lv_obj_t* raw_label_ = nullptr;
  lv_timer_t* touch_timer_ = nullptr;
  Button buttons_[3];
  int active_button_ = -1;
  bool touch_active_ = false;
  static constexpr int kDrawBufferLines = 24;
  alignas(64) uint8_t draw_buffer_[Config::kDisplayWidth * kDrawBufferLines *
                                   sizeof(uint16_t)] = {};
};

}  // namespace XrDap
