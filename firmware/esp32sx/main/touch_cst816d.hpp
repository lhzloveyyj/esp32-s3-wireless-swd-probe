// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>

#include "driver/i2c_master.h"

namespace XrDap
{

enum class TouchGesture : uint8_t
{
  kNone,
  kSwipeDown,
  kSwipeUp,
  kSwipeLeft,
  kSwipeRight,
  kTap,
  kDoubleTap,
  kLongPress,
};

struct TouchEvent
{
  uint8_t fingers = 0;
  uint16_t raw_x = 0;
  uint16_t raw_y = 0;
  uint16_t x = 0;
  uint16_t y = 0;
  TouchGesture gesture = TouchGesture::kNone;
};

/// CST816D 电容触摸屏，I2C 地址 0x15，坐标已转换为 320x172 横屏。
/// CST816D capacitive touch controller at I2C address 0x15, with coordinates converted
/// to the 320x172 landscape display.
class Cst816dTouch
{
 public:
  bool Start();
  bool IsReady() const { return ready_.load(); }
  TouchEvent Poll();

 private:
  bool Init();
  bool ReadRaw(uint8_t (&data)[6]);

  std::atomic<bool> ready_{false};
  i2c_master_bus_handle_t bus_ = nullptr;
  i2c_master_dev_handle_t device_ = nullptr;
  TouchGesture last_gesture_ = TouchGesture::kNone;
};

}  // namespace XrDap
