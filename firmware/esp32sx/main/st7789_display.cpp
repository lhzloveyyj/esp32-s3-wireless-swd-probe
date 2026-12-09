// SPDX-License-Identifier: Apache-2.0
#include "st7789_display.hpp"

#include <algorithm>
#include <cstring>

#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_log.h"
#include "freertos/task.h"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "st7789";
constexpr spi_host_device_t kHost = SPI2_HOST;
constexpr int kSclkGpio = 9;
constexpr int kMosiGpio = 10;
constexpr int kResetGpio = 11;
constexpr int kDcGpio = 12;
constexpr int kCsGpio = 21;
constexpr int kWidth = 240;
constexpr int kHeight = 240;
constexpr int kStripLines = 4;
constexpr uint32_t kPixelClockHz = 10U * 1000U * 1000U;
constexpr uint32_t kTaskStack = 4096;
constexpr unsigned kTaskPriority = 3;

uint16_t Color(uint8_t r, uint8_t g, uint8_t b)
{
  return static_cast<uint16_t>(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
}
}  // namespace

bool St7789Display::Start(int core)
{
  if (started_)
  {
    return true;
  }
  started_ = true;
  core_ = core;
  return xTaskCreatePinnedToCore(&St7789Display::TaskEntry, "st7789", kTaskStack, this,
                                 kTaskPriority, nullptr, core) == pdPASS;
}

void St7789Display::TaskEntry(void* arg)
{
  static_cast<St7789Display*>(arg)->Run();
}

bool St7789Display::OnColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*,
                                void* ctx)
{
  auto* display = static_cast<St7789Display*>(ctx);
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(display->flush_done_, &woken);
  return woken == pdTRUE;
}

bool St7789Display::Init()
{
  io_mutex_ = xSemaphoreCreateMutex();
  flush_done_ = xSemaphoreCreateBinary();
  if (io_mutex_ == nullptr || flush_done_ == nullptr)
  {
    ESP_LOGE(kTag, "synchronization allocation failed");
    return false;
  }

  spi_bus_config_t bus = {};
  bus.mosi_io_num = kMosiGpio;
  bus.miso_io_num = -1;
  bus.sclk_io_num = kSclkGpio;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = kWidth * kStripLines * static_cast<int>(sizeof(uint16_t));
  esp_err_t err = spi_bus_initialize(kHost, &bus, SPI_DMA_CH_AUTO);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "SPI bus initialization failed: %s", esp_err_to_name(err));
    return false;
  }

  esp_lcd_panel_io_spi_config_t io_config = {};
  io_config.cs_gpio_num = kCsGpio;
  io_config.dc_gpio_num = kDcGpio;
  io_config.spi_mode = 3;
  io_config.pclk_hz = kPixelClockHz;
  io_config.trans_queue_depth = 1;
  io_config.on_color_trans_done = &St7789Display::OnColorDone;
  io_config.user_ctx = this;
  io_config.lcd_cmd_bits = 8;
  io_config.lcd_param_bits = 8;
  err = esp_lcd_new_panel_io_spi(static_cast<esp_lcd_spi_bus_handle_t>(kHost), &io_config,
                                 &io_);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "LCD IO initialization failed: %s", esp_err_to_name(err));
    (void)spi_bus_free(kHost);
    return false;
  }

  esp_lcd_panel_dev_config_t panel_config = {};
  panel_config.reset_gpio_num = kResetGpio;
  panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
  panel_config.data_endian = LCD_RGB_DATA_ENDIAN_LITTLE;
  panel_config.bits_per_pixel = 16;
  err = esp_lcd_new_panel_st7789(io_, &panel_config, &panel_);
  if (err == ESP_OK)
  {
    err = esp_lcd_panel_reset(panel_);
  }
  if (err == ESP_OK)
  {
    err = esp_lcd_panel_init(panel_);
  }
  if (err == ESP_OK)
  {
    err = esp_lcd_panel_invert_color(panel_, true);
  }
  if (err == ESP_OK)
  {
    err = esp_lcd_panel_set_gap(panel_, 0, 0);
  }
  if (err == ESP_OK)
  {
    err = esp_lcd_panel_mirror(panel_, false, false);
  }
  if (err == ESP_OK)
  {
    err = esp_lcd_panel_disp_on_off(panel_, true);
  }
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "panel initialization failed: %s", esp_err_to_name(err));
    Release();
    return false;
  }

  ready_.store(true);
  ESP_LOGI(kTag, "ready: 240x240, SCL=%d SDA=%d RES=%d DC=%d CS=%d, BLK fixed on",
           kSclkGpio, kMosiGpio, kResetGpio, kDcGpio, kCsGpio);
  return true;
}

void St7789Display::Release()
{
  ready_.store(false);
  if (panel_ != nullptr)
  {
    (void)esp_lcd_panel_del(panel_);
    panel_ = nullptr;
  }
  if (io_ != nullptr)
  {
    (void)esp_lcd_panel_io_del(io_);
    io_ = nullptr;
  }
  (void)spi_bus_free(kHost);
}

bool St7789Display::DrawBitmap(int x_start, int y_start, int x_end, int y_end,
                               const void* pixels)
{
  if (!ready_.load() || pixels == nullptr || x_start < 0 || y_start < 0 ||
      x_end > kWidth || y_end > kHeight || x_start >= x_end || y_start >= y_end)
  {
    return false;
  }
  if (xSemaphoreTake(io_mutex_, pdMS_TO_TICKS(1000)) != pdTRUE)
  {
    return false;
  }
  (void)xSemaphoreTake(flush_done_, 0);
  const esp_err_t err =
      esp_lcd_panel_draw_bitmap(panel_, x_start, y_start, x_end, y_end, pixels);
  const bool complete =
      err == ESP_OK && xSemaphoreTake(flush_done_, pdMS_TO_TICKS(2000)) == pdTRUE;
  xSemaphoreGive(io_mutex_);
  return complete;
}

bool St7789Display::FillRect(int x_start, int y_start, int x_end, int y_end,
                             uint16_t rgb565)
{
  if (!ready_.load() || x_start < 0 || y_start < 0 || x_end > kWidth ||
      y_end > kHeight || x_start >= x_end || y_start >= y_end)
  {
    return false;
  }

  auto* pixels = strip_buffer_;
  for (int y = y_start; y < y_end; y += kStripLines)
  {
    const int lines = std::min(kStripLines, y_end - y);
    const size_t count =
        static_cast<size_t>(x_end - x_start) * static_cast<size_t>(lines);
    for (size_t i = 0; i < count; ++i)
    {
      pixels[i] = rgb565;
    }
    if (!DrawBitmap(x_start, y, x_end, y + lines, pixels))
    {
      return false;
    }
  }
  return true;
}

bool St7789Display::ShowTestPattern()
{
  const uint16_t colors[] = {
      Color(255, 0, 0), Color(0, 255, 0), Color(0, 0, 255),
      Color(255, 255, 0), Color(0, 255, 255), Color(255, 255, 255),
  };
  for (int band = 0; band < 6; ++band)
  {
    if (!FillRect(0, band * 40, kWidth, (band + 1) * 40, colors[band]))
    {
      return false;
    }
  }
  return true;
}

void St7789Display::Run()
{
  if (!Init())
  {
    vTaskDelete(nullptr);
    return;
  }
  if (!ShowTestPattern())
  {
    ESP_LOGW(kTag, "test pattern failed");
  }
  vTaskDelete(nullptr);
}

}  // namespace XrDap
