// SPDX-License-Identifier: Apache-2.0
#include "ui_dashboard.hpp"

#include <cstdio>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "st7735_display.hpp"
#include "wifi_sta.hpp"

extern "C" void* lv_malloc_core(size_t size)
{
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void lv_mem_init() {}
extern "C" void lv_mem_deinit() {}

extern "C" void* lv_realloc_core(void* data, size_t size)
{
  return heap_caps_realloc(data, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void lv_free_core(void* data) { heap_caps_free(data); }

extern "C" void lv_mem_monitor_core(lv_mem_monitor_t* monitor)
{
  if (monitor != nullptr)
  {
    *monitor = {};
    monitor->total_size = static_cast<uint32_t>(
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    monitor->free_size = monitor->total_size;
    monitor->free_biggest_size = static_cast<uint32_t>(
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
}

extern "C" lv_result_t lv_mem_test_core() { return LV_RESULT_OK; }

namespace XrDap
{
namespace
{
constexpr char kTag[] = "ui";
constexpr uint32_t kStackSize = 16 * 1024;
constexpr unsigned kPriority = 4;
constexpr uint32_t kPagePeriodMs = 4000;
constexpr uint32_t kDataPeriodMs = 1000;
constexpr uint32_t kBackground = 0x080D18;
constexpr uint32_t kPanel = 0x142033;
constexpr uint32_t kWhite = 0xF3F6FC;
constexpr uint32_t kMuted = 0x8EA2BF;
constexpr uint32_t kGreen = 0x3DDC84;
constexpr uint32_t kBlue = 0x2F81F7;
constexpr uint32_t kOrange = 0xF5A524;

uint32_t TickMs()
{
  return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

const char* WifiText()
{
  switch (WifiStaGetLink())
  {
    case WifiLink::UP:
      return "AP READY";
    case WifiLink::JOINING:
      return "STARTING";
    default:
      return "OFF";
  }
}
}  // namespace

UiDashboard::UiDashboard(St7735Display& display) : display_(display) {}

bool UiDashboard::Start(int core)
{
  if (started_)
  {
    return true;
  }
  started_ = true;
  core_ = core;
  return xTaskCreatePinnedToCoreWithCaps(
             &UiDashboard::TaskEntry, "ui", kStackSize, this, kPriority, nullptr, core,
             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void UiDashboard::TaskEntry(void* arg) { static_cast<UiDashboard*>(arg)->Run(); }

void UiDashboard::Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels)
{
  auto* self = static_cast<UiDashboard*>(lv_display_get_user_data(display));
  (void)self->display_.DrawBitmap(area->x1, area->y1, area->x2 + 1, area->y2 + 1,
                                  pixels);
  lv_display_flush_ready(display);
}

lv_obj_t* UiDashboard::AddLabel(lv_obj_t* parent, int x, int y, const char* text,
                                uint32_t color, const lv_font_t* font)
{
  lv_obj_t* label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_obj_set_pos(label, x, y);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  lv_obj_set_style_text_font(label, font != nullptr ? font : &lv_font_montserrat_10, 0);
  return label;
}

lv_obj_t* UiDashboard::CreatePage(const char* title, uint32_t color,
                                  const char* page_number)
{
  lv_obj_t* page = lv_obj_create(nullptr);
  lv_obj_set_size(page, 80, 160);
  lv_obj_set_style_bg_color(page, lv_color_hex(kBackground), 0);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(page, 0, 0);
  lv_obj_set_style_pad_all(page, 0, 0);
  lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* header = lv_obj_create(page);
  lv_obj_set_pos(header, 0, 0);
  lv_obj_set_size(header, 80, 20);
  lv_obj_set_style_bg_color(header, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(header, 0, 0);
  lv_obj_set_style_radius(header, 0, 0);
  lv_obj_set_style_pad_all(header, 0, 0);
  AddLabel(header, 4, 3, title, kWhite, &lv_font_montserrat_12);

  AddLabel(page, 68, 146, page_number, kMuted, &lv_font_montserrat_10);
  return page;
}

void UiDashboard::BuildUi()
{
  pages_[0] = CreatePage("SYSTEM", kBlue, "1/3");
  AddLabel(pages_[0], 5, 27, "Wi-Fi", kMuted);
  wifi_label_ = AddLabel(pages_[0], 5, 41, WifiText(), kGreen, &lv_font_montserrat_12);
  AddLabel(pages_[0], 5, 60, "SSID", kMuted);
  AddLabel(pages_[0], 5, 74, "XR-DAP-S3", kWhite);
  AddLabel(pages_[0], 5, 93, "IP", kMuted);
  AddLabel(pages_[0], 5, 107, "192.168.4.1", kWhite);
  AddLabel(pages_[0], 5, 128, "SWD  3241", kGreen);

  pages_[1] = CreatePage("PORTS", kOrange, "2/3");
  AddLabel(pages_[1], 5, 28, "UART", kMuted);
  AddLabel(pages_[1], 43, 28, "23", kWhite);
  AddLabel(pages_[1], 5, 48, "ESP", kMuted);
  AddLabel(pages_[1], 43, 48, "3334", kWhite);
  AddLabel(pages_[1], 5, 68, "USB", kMuted);
  AddLabel(pages_[1], 43, 68, "3335", kGreen);
  AddLabel(pages_[1], 5, 88, "OTA", kMuted);
  AddLabel(pages_[1], 43, 88, "3336", kGreen);
  AddLabel(pages_[1], 5, 108, "DAP", kMuted);
  AddLabel(pages_[1], 43, 108, "3241", kGreen);
  AddLabel(pages_[1], 5, 128, "USB CDC HOST", kBlue);

  pages_[2] = CreatePage("MEMORY", kGreen, "3/3");
  AddLabel(pages_[2], 5, 27, "INTERNAL", kMuted);
  heap_label_ = AddLabel(pages_[2], 5, 42, "--", kWhite);
  AddLabel(pages_[2], 5, 66, "PSRAM", kMuted);
  psram_label_ = AddLabel(pages_[2], 5, 81, "--", kWhite);
  AddLabel(pages_[2], 5, 106, "UPTIME", kMuted);
  uptime_label_ = AddLabel(pages_[2], 5, 121, "--", kWhite);
}

void UiDashboard::OnPageTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  self->page_ = static_cast<uint8_t>((self->page_ + 1U) % 3U);
  lv_screen_load(self->pages_[self->page_]);
}

void UiDashboard::OnDataTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  self->UpdateData();
}

void UiDashboard::UpdateData()
{
  char text[32];
  lv_label_set_text(wifi_label_, WifiText());
  lv_obj_set_style_text_color(
      wifi_label_, lv_color_hex(WifiStaGetLink() == WifiLink::UP ? kGreen : kOrange), 0);

  const unsigned heap_free = static_cast<unsigned>(
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  std::snprintf(text, sizeof(text), "%u KB", heap_free / 1024U);
  lv_label_set_text(heap_label_, text);

  const unsigned psram_free = static_cast<unsigned>(
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  std::snprintf(text, sizeof(text), "%.1f MB", psram_free / (1024.0 * 1024.0));
  lv_label_set_text(psram_label_, text);

  const unsigned seconds = static_cast<unsigned>(esp_timer_get_time() / 1000000);
  std::snprintf(text, sizeof(text), "%u s", seconds);
  lv_label_set_text(uptime_label_, text);
}

void UiDashboard::Run()
{
  for (int i = 0; i < 500 && !display_.IsReady(); ++i)
  {
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  if (!display_.IsReady())
  {
    ESP_LOGE(kTag, "display not ready");
    vTaskDeleteWithCaps(nullptr);
    return;
  }

  lv_init();
  lv_tick_set_cb(&TickMs);
  display_driver_ = lv_display_create(80, 160);
  if (display_driver_ == nullptr)
  {
    ESP_LOGE(kTag, "LVGL display allocation failed");
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  lv_display_set_color_format(display_driver_, LV_COLOR_FORMAT_RGB565_SWAPPED);
  lv_display_set_buffers(display_driver_, draw_buffer_1_, draw_buffer_2_,
                         sizeof(draw_buffer_1_), LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(display_driver_, &UiDashboard::Flush);
  lv_display_set_user_data(display_driver_, this);
  lv_display_set_default(display_driver_);

  BuildUi();
  UpdateData();
  lv_screen_load(pages_[0]);
  page_timer_ = lv_timer_create(&UiDashboard::OnPageTimer, kPagePeriodMs, this);
  data_timer_ = lv_timer_create(&UiDashboard::OnDataTimer, kDataPeriodMs, this);
  ESP_LOGI(kTag, "LVGL dashboard ready");

  for (;;)
  {
    const uint32_t wait_ms = lv_timer_handler();
    vTaskDelay(pdMS_TO_TICKS(wait_ms > 20U ? 20U : (wait_ms == 0U ? 1U : wait_ms)));
  }
}

}  // namespace XrDap
