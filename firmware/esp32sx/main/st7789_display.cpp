// SPDX-License-Identifier: Apache-2.0
#include "st7789_display.hpp"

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
constexpr char kTag[] = "st7789";
constexpr spi_host_device_t kHost = SPI2_HOST;
constexpr int kWidth = Config::kDisplayWidth;
constexpr int kHeight = Config::kDisplayHeight;
constexpr int kStripLines = 4;
constexpr uint32_t kPixelClockHz = 60U * 1000U * 1000U;
constexpr size_t kMaxTransferBytes =
    static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight) * sizeof(uint16_t);
constexpr uint32_t kTaskStack = 4096;
constexpr unsigned kTaskPriority = 3;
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
  const auto callback = display->transfer_done_cb_;
  void* callback_ctx = display->transfer_done_ctx_;
  display->transfer_done_cb_ = nullptr;
  display->transfer_done_ctx_ = nullptr;
  display->transfer_busy_.store(false, std::memory_order_release);
  if (callback != nullptr)
  {
    callback(callback_ctx);
  }
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(display->flush_done_, &woken);
  return woken == pdTRUE;
}

bool St7789Display::Command(uint8_t cmd, const uint8_t* data, size_t len)
{
  return esp_lcd_panel_io_tx_param(io_, cmd, data, len) == ESP_OK;
}

bool St7789Display::ResetPanel()
{
  gpio_config_t reset = {};
  reset.pin_bit_mask = 1ULL << Config::kDisplayResetGpio;
  reset.mode = GPIO_MODE_OUTPUT;
  reset.pull_down_en = GPIO_PULLDOWN_DISABLE;
  reset.pull_up_en = GPIO_PULLUP_DISABLE;
  reset.intr_type = GPIO_INTR_DISABLE;
  if (gpio_config(&reset) != ESP_OK)
  {
    return false;
  }
  const auto pin = static_cast<gpio_num_t>(Config::kDisplayResetGpio);
  (void)gpio_set_level(pin, 1);
  vTaskDelay(pdMS_TO_TICKS(20));
  (void)gpio_set_level(pin, 0);
  vTaskDelay(pdMS_TO_TICKS(20));
  (void)gpio_set_level(pin, 1);
  vTaskDelay(pdMS_TO_TICKS(120));
  return true;
}

bool St7789Display::SetWindow(int x_start, int y_start, int x_end, int y_end)
{
  const uint16_t x0 =
      static_cast<uint16_t>(x_start + Config::kDisplayOffsetX);
  const uint16_t x1 =
      static_cast<uint16_t>(x_end - 1 + Config::kDisplayOffsetX);
  const uint16_t y0 =
      static_cast<uint16_t>(y_start + Config::kDisplayOffsetY);
  const uint16_t y1 =
      static_cast<uint16_t>(y_end - 1 + Config::kDisplayOffsetY);
  const uint8_t columns[] = {
      static_cast<uint8_t>(x0 >> 8), static_cast<uint8_t>(x0),
      static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1),
  };
  const uint8_t rows[] = {
      static_cast<uint8_t>(y0 >> 8), static_cast<uint8_t>(y0),
      static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1),
  };
  return Command(0x2A, columns, sizeof(columns)) &&
         Command(0x2B, rows, sizeof(rows));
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
  bus.mosi_io_num = Config::kDisplayMosiGpio;
  bus.miso_io_num = -1;
  bus.sclk_io_num = Config::kDisplaySclkGpio;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = static_cast<int>(kMaxTransferBytes);
  esp_err_t err = spi_bus_initialize(kHost, &bus, SPI_DMA_CH_AUTO);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "SPI bus initialization failed: %s", esp_err_to_name(err));
    return false;
  }

  esp_lcd_panel_io_spi_config_t io_config = {};
  io_config.cs_gpio_num = Config::kDisplayCsGpio;
  io_config.dc_gpio_num = Config::kDisplayDcGpio;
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
  if (!ResetPanel())
  {
    ESP_LOGE(kTag, "panel reset GPIO failed");
    Release();
    return false;
  }

  const uint8_t madctl[] = {Config::kDisplayMadctl};
  const uint8_t colmod[] = {0x55};
  // ST7789 默认使用显存大端字节序，与 LVGL 的 RGB565_SWAPPED 一致。
  // ST7789 uses big-endian frame-memory data by default, matching RGB565_SWAPPED in LVGL.
  const uint8_t ramctrl[] = {0x00, 0xF0};

  bool ok = Command(0x01);
  vTaskDelay(pdMS_TO_TICKS(150));
  ok = ok && Command(0x11);
  vTaskDelay(pdMS_TO_TICKS(120));
  ok = ok && Command(0x36, madctl, sizeof(madctl));
  ok = ok && Command(0x3A, colmod, sizeof(colmod));
  vTaskDelay(pdMS_TO_TICKS(10));
  ok = ok && Command(0xB0, ramctrl, sizeof(ramctrl));
  ok = ok && Command(Config::kDisplayInverted ? 0x21 : 0x20);
  ok = ok && Command(0x13);
  vTaskDelay(pdMS_TO_TICKS(10));
  // 保持显示关闭，等开机页第一帧写完再发送 0x29，避免露出 ST7789 GRAM 里的旧画面。
  // Keep the panel off until the first boot frame is complete, so stale GRAM content
  // from before reset cannot appear.
  ok = ok && Command(0x28);
  if (!ok)
  {
    ESP_LOGE(kTag, "ST7789 initialization command failed");
    Release();
    return false;
  }

  ready_.store(true);
  ESP_LOGI(kTag,
           "ready: %dx%d, SCL=%d SDA=%d RES=%d DC=%d CS=%d, offset=%d,%d, MADCTL=0x%02X",
           kWidth, kHeight, Config::kDisplaySclkGpio, Config::kDisplayMosiGpio,
           Config::kDisplayResetGpio, Config::kDisplayDcGpio, Config::kDisplayCsGpio,
           Config::kDisplayOffsetX, Config::kDisplayOffsetY, Config::kDisplayMadctl);
  return true;
}

bool St7789Display::DisplayOn()
{
  if (!ready_.load())
  {
    return false;
  }
  if (xSemaphoreTake(io_mutex_, pdMS_TO_TICKS(1000)) != pdTRUE)
  {
    return false;
  }
  const bool ok = Command(0x29);
  xSemaphoreGive(io_mutex_);
  return ok;
}

void St7789Display::Release()
{
  ready_.store(false);
  if (io_ != nullptr)
  {
    (void)esp_lcd_panel_io_del(io_);
    io_ = nullptr;
  }
  (void)spi_bus_free(kHost);
  gpio_reset_pin(static_cast<gpio_num_t>(Config::kDisplayResetGpio));
}

bool St7789Display::DrawBitmap(int x_start, int y_start, int x_end, int y_end,
                               const void* pixels)
{
  if (!StartBitmap(x_start, y_start, x_end, y_end, pixels, nullptr, nullptr))
  {
    return false;
  }
  return xSemaphoreTake(flush_done_, pdMS_TO_TICKS(2000)) == pdTRUE;
}

bool St7789Display::DrawBitmapAsync(int x_start, int y_start, int x_end, int y_end,
                                    const void* pixels, TransferDoneCallback done,
                                    void* done_ctx)
{
  return StartBitmap(x_start, y_start, x_end, y_end, pixels, done, done_ctx);
}

bool St7789Display::StartBitmap(int x_start, int y_start, int x_end, int y_end,
                                const void* pixels, TransferDoneCallback done, void* done_ctx)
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
  if (transfer_busy_.exchange(true, std::memory_order_acq_rel))
  {
    xSemaphoreGive(io_mutex_);
    return false;
  }
  (void)xSemaphoreTake(flush_done_, 0);
  transfer_done_cb_ = done;
  transfer_done_ctx_ = done_ctx;
  const size_t bytes =
      static_cast<size_t>(x_end - x_start) * static_cast<size_t>(y_end - y_start) *
      sizeof(uint16_t);
  const bool started = SetWindow(x_start, y_start, x_end, y_end) &&
                       esp_lcd_panel_io_tx_color(io_, 0x2C, pixels, bytes) == ESP_OK;
  if (!started)
  {
    transfer_done_cb_ = nullptr;
    transfer_done_ctx_ = nullptr;
    transfer_busy_.store(false, std::memory_order_release);
  }
  xSemaphoreGive(io_mutex_);
  return started;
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

void St7789Display::Run()
{
  if (!Init())
  {
    vTaskDelete(nullptr);
    return;
  }
  vTaskDelete(nullptr);
}

}  // namespace XrDap
