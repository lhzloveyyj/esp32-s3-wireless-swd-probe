// SPDX-License-Identifier: Apache-2.0
#include "touch_cst816d.hpp"

#include <algorithm>
#include <utility>

#include "config.hpp"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "cst816d";
constexpr uint8_t kRegisterGesture = 0x01;
constexpr uint32_t kI2cSpeedHz = 400U * 1000U;
constexpr int kI2cTimeoutMs = 10;

TouchGesture MapGesture(uint8_t raw)
{
  int dx = 0;
  int dy = 0;
  switch (raw)
  {
    case 0x01:
      dy = 1;
      break;
    case 0x02:
      dy = -1;
      break;
    case 0x03:
      dx = -1;
      break;
    case 0x04:
      dx = 1;
      break;
    case 0x05:
      return TouchGesture::kTap;
    case 0x0B:
      return TouchGesture::kDoubleTap;
    case 0x0C:
      return TouchGesture::kLongPress;
    default:
      return TouchGesture::kNone;
  }

  if (Config::kTouchSwapXY)
  {
    std::swap(dx, dy);
  }
  if (Config::kTouchInvertX)
  {
    dx = -dx;
  }
  if (Config::kTouchInvertY)
  {
    dy = -dy;
  }

  if (dx < 0)
  {
    return TouchGesture::kSwipeLeft;
  }
  if (dx > 0)
  {
    return TouchGesture::kSwipeRight;
  }
  if (dy < 0)
  {
    return TouchGesture::kSwipeUp;
  }
  if (dy > 0)
  {
    return TouchGesture::kSwipeDown;
  }
  return TouchGesture::kNone;
}

TouchEvent MakeEvent(const uint8_t (&data)[6])
{
  TouchEvent event;
  event.fingers = data[1] & 0x0FU;
  event.gesture = MapGesture(data[0]);

  const uint16_t raw_x =
      static_cast<uint16_t>(((data[2] & 0x0FU) << 8) | data[3]);
  const uint16_t raw_y =
      static_cast<uint16_t>(((data[4] & 0x0FU) << 8) | data[5]);
  event.raw_x = raw_x;
  event.raw_y = raw_y;

  const int source_x = Config::kTouchSwapXY ? raw_y : raw_x;
  const int source_y = Config::kTouchSwapXY ? raw_x : raw_y;
  const int source_x_max =
      (Config::kTouchSwapXY ? Config::kTouchRawHeight : Config::kTouchRawWidth) - 1;
  const int source_y_max =
      (Config::kTouchSwapXY ? Config::kTouchRawWidth : Config::kTouchRawHeight) - 1;
  int x = std::clamp(source_x, 0, source_x_max) * (Config::kDisplayWidth - 1) /
          source_x_max;
  int y = std::clamp(source_y, 0, source_y_max) * (Config::kDisplayHeight - 1) /
          source_y_max;
  if (Config::kTouchInvertX)
  {
    x = Config::kDisplayWidth - 1 - x;
  }
  if (Config::kTouchInvertY)
  {
    y = Config::kDisplayHeight - 1 - y;
  }
  event.x = static_cast<uint16_t>(
      std::clamp(x, 0, Config::kDisplayWidth - 1));
  event.y = static_cast<uint16_t>(
      std::clamp(y, 0, Config::kDisplayHeight - 1));
  return event;
}
}  // namespace

bool Cst816dTouch::Start()
{
  if (ready_.load())
  {
    return true;
  }
  return Init();
}

bool Cst816dTouch::Init()
{
  if constexpr (Config::kTouchResetGpio >= 0)
  {
    gpio_config_t reset = {};
    reset.pin_bit_mask = 1ULL << Config::kTouchResetGpio;
    reset.mode = GPIO_MODE_OUTPUT;
    reset.pull_down_en = GPIO_PULLDOWN_DISABLE;
    reset.pull_up_en = GPIO_PULLUP_DISABLE;
    reset.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&reset) != ESP_OK)
    {
      ESP_LOGE(kTag, "reset GPIO configuration failed");
      return false;
    }
    const auto pin = static_cast<gpio_num_t>(Config::kTouchResetGpio);
    (void)gpio_set_level(pin, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    (void)gpio_set_level(pin, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    (void)gpio_set_level(pin, 1);
    vTaskDelay(pdMS_TO_TICKS(80));
  }

  if constexpr (Config::kTouchIntGpio >= 0)
  {
    gpio_config_t interrupt = {};
    interrupt.pin_bit_mask = 1ULL << Config::kTouchIntGpio;
    interrupt.mode = GPIO_MODE_INPUT;
    interrupt.pull_down_en = GPIO_PULLDOWN_DISABLE;
    interrupt.pull_up_en = GPIO_PULLUP_ENABLE;
    interrupt.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&interrupt) != ESP_OK)
    {
      ESP_LOGE(kTag, "interrupt GPIO configuration failed");
      return false;
    }
  }

  i2c_master_bus_config_t bus_config = {};
  bus_config.i2c_port = I2C_NUM_0;
  bus_config.sda_io_num = static_cast<gpio_num_t>(Config::kTouchSdaGpio);
  bus_config.scl_io_num = static_cast<gpio_num_t>(Config::kTouchSclGpio);
  bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
  bus_config.glitch_ignore_cnt = 7;
  bus_config.flags.enable_internal_pullup = true;
  esp_err_t err = i2c_new_master_bus(&bus_config, &bus_);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "I2C bus initialization failed: %s", esp_err_to_name(err));
    return false;
  }

  i2c_device_config_t device_config = {};
  device_config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  device_config.device_address = Config::kTouchAddress;
  device_config.scl_speed_hz = kI2cSpeedHz;
  err = i2c_master_bus_add_device(bus_, &device_config, &device_);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "I2C device initialization failed: %s", esp_err_to_name(err));
    (void)i2c_del_master_bus(bus_);
    bus_ = nullptr;
    return false;
  }

  ready_.store(true);
  uint8_t probe[6] = {};
  if (!ReadRaw(probe))
  {
    ESP_LOGW(kTag, "no response at address 0x%02X", Config::kTouchAddress);
  }
  ESP_LOGI(kTag, "ready: SDA=%d SCL=%d INT=%d RST=%d address=0x%02X",
           Config::kTouchSdaGpio, Config::kTouchSclGpio, Config::kTouchIntGpio,
           Config::kTouchResetGpio, Config::kTouchAddress);
  return true;
}

bool Cst816dTouch::ReadRaw(uint8_t (&data)[6])
{
  uint8_t reg = kRegisterGesture;
  return i2c_master_transmit_receive(device_, &reg, 1, data, sizeof(data),
                                     kI2cTimeoutMs) == ESP_OK;
}

TouchEvent Cst816dTouch::Poll()
{
  if (!ready_.load())
  {
    return {};
  }
  uint8_t data[6] = {};
  if (!ReadRaw(data))
  {
    return {};
  }

  TouchEvent event = MakeEvent(data);
  if (event.gesture != TouchGesture::kNone)
  {
    if (event.gesture == last_gesture_)
    {
      event.gesture = TouchGesture::kNone;
    }
    else
    {
      last_gesture_ = event.gesture;
    }
  }
  else if (data[0] == 0U)
  {
    last_gesture_ = TouchGesture::kNone;
  }
  if (event.fingers == 0U && event.gesture == TouchGesture::kNone)
  {
    return {};
  }
  return event;
}

}  // namespace XrDap
