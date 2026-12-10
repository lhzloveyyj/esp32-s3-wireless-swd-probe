// SPDX-License-Identifier: Apache-2.0
#include "st7735_display.hpp"

#include <algorithm>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/task.h"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "st7735";
constexpr spi_host_device_t kHost = SPI2_HOST;
constexpr int kSclkGpio = 9;
constexpr int kMosiGpio = 10;
constexpr int kResetGpio = 11;
constexpr int kDcGpio = 12;
constexpr int kCsGpio = 21;
constexpr int kWidth = 80;
constexpr int kHeight = 160;
constexpr int kOffsetX = 26;
constexpr int kOffsetY = 1;
constexpr int kStripLines = 4;
constexpr uint32_t kPixelClockHz = 10U * 1000U * 1000U;
constexpr uint32_t kTaskStack = 4096;
constexpr unsigned kTaskPriority = 3;

uint16_t Color(uint8_t r, uint8_t g, uint8_t b)
{
  const uint16_t native =
      static_cast<uint16_t>(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
  return static_cast<uint16_t>((native >> 8) | (native << 8));
}
}  // namespace

bool St7735Display::Start(int core)
{
  if (started_)
  {
    return true;
  }
  started_ = true;
  core_ = core;
  return xTaskCreatePinnedToCore(&St7735Display::TaskEntry, "st7735", kTaskStack, this,
                                 kTaskPriority, nullptr, core) == pdPASS;
}

void St7735Display::TaskEntry(void* arg)
{
  static_cast<St7735Display*>(arg)->Run();
}

bool St7735Display::OnColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*,
                                void* ctx)
{
  auto* display = static_cast<St7735Display*>(ctx);
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(display->flush_done_, &woken);
  return woken == pdTRUE;
}

bool St7735Display::Command(uint8_t cmd, const uint8_t* data, size_t len)
{
  return esp_lcd_panel_io_tx_param(io_, cmd, data, len) == ESP_OK;
}

bool St7735Display::ResetPanel()
{
  gpio_config_t reset = {};
  reset.pin_bit_mask = 1ULL << kResetGpio;
  reset.mode = GPIO_MODE_OUTPUT;
  reset.pull_down_en = GPIO_PULLDOWN_DISABLE;
  reset.pull_up_en = GPIO_PULLUP_DISABLE;
  reset.intr_type = GPIO_INTR_DISABLE;
  if (gpio_config(&reset) != ESP_OK)
  {
    return false;
  }
  (void)gpio_set_level(static_cast<gpio_num_t>(kResetGpio), 1);
  vTaskDelay(pdMS_TO_TICKS(20));
  (void)gpio_set_level(static_cast<gpio_num_t>(kResetGpio), 0);
  vTaskDelay(pdMS_TO_TICKS(20));
  (void)gpio_set_level(static_cast<gpio_num_t>(kResetGpio), 1);
  vTaskDelay(pdMS_TO_TICKS(120));
  return true;
}

bool St7735Display::SetWindow(int x_start, int y_start, int x_end, int y_end)
{
  const uint16_t x0 = static_cast<uint16_t>(x_start + kOffsetX);
  const uint16_t x1 = static_cast<uint16_t>(x_end - 1 + kOffsetX);
  const uint16_t y0 = static_cast<uint16_t>(y_start + kOffsetY);
  const uint16_t y1 = static_cast<uint16_t>(y_end - 1 + kOffsetY);
  const uint8_t columns[] = {
      static_cast<uint8_t>(x0 >> 8), static_cast<uint8_t>(x0),
      static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1),
  };
  const uint8_t rows[] = {
      static_cast<uint8_t>(y0 >> 8), static_cast<uint8_t>(y0),
      static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1),
  };
  return Command(0x2A, columns, sizeof(columns)) && Command(0x2B, rows, sizeof(rows));
}

bool St7735Display::Init()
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
  io_config.on_color_trans_done = &St7735Display::OnColorDone;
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
  if (!ResetPanel())
  {
    ESP_LOGE(kTag, "panel reset GPIO failed");
    Release();
    return false;
  }

  const uint8_t frmctr1[] = {0x01, 0x2C, 0x2D};
  const uint8_t frmctr2[] = {0x01, 0x2C, 0x2D};
  const uint8_t frmctr3[] = {0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D};
  const uint8_t invctr[] = {0x07};
  const uint8_t pwctr1[] = {0xA2, 0x02, 0x84};
  const uint8_t pwctr2[] = {0xC5};
  const uint8_t pwctr3[] = {0x0A, 0x00};
  const uint8_t pwctr4[] = {0x8A, 0x2A};
  const uint8_t pwctr5[] = {0x8A, 0xEE};
  const uint8_t vmctr1[] = {0x0E};
  const uint8_t madctl[] = {0xC8};
  const uint8_t colmod[] = {0x05};
  const uint8_t gamma_p[] = {0x02, 0x1C, 0x07, 0x12, 0x37, 0x32,
                             0x29, 0x2D, 0x29, 0x25, 0x2B, 0x39,
                             0x00, 0x01, 0x03, 0x10};
  const uint8_t gamma_n[] = {0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C,
                             0x29, 0x2D, 0x2E, 0x2E, 0x37, 0x3F,
                             0x00, 0x00, 0x02, 0x10};

  bool ok = Command(0x01);
  vTaskDelay(pdMS_TO_TICKS(120));
  ok = ok && Command(0x11);
  vTaskDelay(pdMS_TO_TICKS(120));
  ok = ok && Command(0xB1, frmctr1, sizeof(frmctr1));
  ok = ok && Command(0xB2, frmctr2, sizeof(frmctr2));
  ok = ok && Command(0xB3, frmctr3, sizeof(frmctr3));
  ok = ok && Command(0xB4, invctr, sizeof(invctr));
  ok = ok && Command(0xC0, pwctr1, sizeof(pwctr1));
  ok = ok && Command(0xC1, pwctr2, sizeof(pwctr2));
  ok = ok && Command(0xC2, pwctr3, sizeof(pwctr3));
  ok = ok && Command(0xC3, pwctr4, sizeof(pwctr4));
  ok = ok && Command(0xC4, pwctr5, sizeof(pwctr5));
  ok = ok && Command(0xC5, vmctr1, sizeof(vmctr1));
  ok = ok && Command(0x20);
  ok = ok && Command(0x36, madctl, sizeof(madctl));
  ok = ok && Command(0x3A, colmod, sizeof(colmod));
  ok = ok && Command(0xE0, gamma_p, sizeof(gamma_p));
  ok = ok && Command(0xE1, gamma_n, sizeof(gamma_n));
  ok = ok && Command(0x13);
  vTaskDelay(pdMS_TO_TICKS(10));
  ok = ok && Command(0x29);
  vTaskDelay(pdMS_TO_TICKS(100));
  if (!ok)
  {
    ESP_LOGE(kTag, "ST7735S initialization command failed");
    Release();
    return false;
  }

  ready_.store(true);
  ESP_LOGI(kTag, "ready: 80x160, SCL=%d SDA=%d RES=%d DC=%d CS=%d, offset=%d,%d",
           kSclkGpio, kMosiGpio, kResetGpio, kDcGpio, kCsGpio, kOffsetX, kOffsetY);
  return true;
}

void St7735Display::Release()
{
  ready_.store(false);
  if (io_ != nullptr)
  {
    (void)esp_lcd_panel_io_del(io_);
    io_ = nullptr;
  }
  (void)spi_bus_free(kHost);
  gpio_reset_pin(static_cast<gpio_num_t>(kResetGpio));
}

bool St7735Display::DrawBitmap(int x_start, int y_start, int x_end, int y_end,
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
  const size_t bytes =
      static_cast<size_t>(x_end - x_start) * static_cast<size_t>(y_end - y_start) *
      sizeof(uint16_t);
  const bool complete = SetWindow(x_start, y_start, x_end, y_end) &&
                        esp_lcd_panel_io_tx_color(io_, 0x2C, pixels, bytes) == ESP_OK &&
                        xSemaphoreTake(flush_done_, pdMS_TO_TICKS(2000)) == pdTRUE;
  xSemaphoreGive(io_mutex_);
  return complete;
}

bool St7735Display::FillRect(int x_start, int y_start, int x_end, int y_end,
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

bool St7735Display::ShowTestPattern()
{
  const uint16_t colors[] = {
      Color(255, 0, 0),   Color(0, 255, 0),   Color(0, 0, 255),
      Color(255, 255, 0), Color(0, 255, 255), Color(255, 0, 255),
      Color(255, 255, 255), Color(0, 0, 0),
  };
  for (int band = 0; band < 8; ++band)
  {
    if (!FillRect(0, band * 20, kWidth, (band + 1) * 20, colors[band]))
    {
      return false;
    }
  }
  return true;
}

void St7735Display::Run()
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
