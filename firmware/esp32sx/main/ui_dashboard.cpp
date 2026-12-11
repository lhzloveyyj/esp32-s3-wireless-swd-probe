// SPDX-License-Identifier: Apache-2.0
#include "ui_dashboard.hpp"

#include <cstdio>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "n32_update_status.hpp"
#include "st7735_display.hpp"
#include "wifi_sta.hpp"

extern "C" const uint8_t boot_animation_gif_start[]
    asm("_binary_boot_animation_gif_start");
extern "C" const uint8_t boot_animation_gif_end[]
    asm("_binary_boot_animation_gif_end");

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
constexpr unsigned kPriority = 6;
constexpr uint32_t kPagePeriodMs = 3500;
constexpr uint32_t kDataPeriodMs = 1000;
constexpr uint32_t kAnimationPeriodMs = 300;
constexpr uint32_t kHandlerMaxSleepMs = 2;
constexpr uint8_t kAutoPageCount = 4;
constexpr uint8_t kUpdatePage = 4;
constexpr uint32_t kUpdateTimerPeriodMs = 100;
constexpr uint32_t kUpdateResultHoldMs = 2000;
constexpr uint32_t kBootAnimationMs = 2200;
constexpr uint32_t kBackground = 0x080D18;
constexpr uint32_t kPageBackground = 0xFFFFFF;
constexpr uint32_t kWhite = 0xFFFFFF;
constexpr uint32_t kText = 0x182230;
constexpr uint32_t kMuted = 0x667085;
constexpr uint32_t kGreen = 0x20B26B;
constexpr uint32_t kLightGreen = 0x7CE8A3;
constexpr uint32_t kBlue = 0x2F81F7;
constexpr uint32_t kOrange = 0xF5A524;
constexpr uint32_t kOrangeText = 0xE79516;
constexpr uint32_t kPink = 0xF06FA8;
constexpr uint32_t kPinkText = 0xD93B80;
constexpr uint32_t kDarkGreen = 0x153F27;
constexpr uint32_t kRed = 0xE5485B;
constexpr uint32_t kBlueCard = 0xEDF4FF;
constexpr uint32_t kBlueBorder = 0xD4E5FF;
constexpr uint32_t kOrangeCard = 0xFFF5E3;
constexpr uint32_t kOrangeBorder = 0xFBE0B2;
constexpr uint32_t kPinkCard = 0xFFF0F6;
constexpr uint32_t kPinkBorder = 0xF8CFE0;
constexpr uint32_t kGreenCard = 0xF0FBF4;
constexpr uint32_t kGreenBorder = 0xD4F2DF;
constexpr uint32_t kBarTrack = 0xD9E5F3;

uint32_t TickMs()
{
  return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

const char* UpdateModeText(UpdateMode mode)
{
  switch (mode)
  {
    case UpdateMode::kSwd:
      return "SWD FLASH";
    case UpdateMode::kUsbOta:
      return "USB OTA";
    default:
      return "N32 UPDATE";
  }
}

const char* UpdatePhaseText(UpdatePhase phase)
{
  switch (phase)
  {
    case UpdatePhase::kPreparing:
      return "PREPARING";
    case UpdatePhase::kErasing:
      return "ERASING";
    case UpdatePhase::kProgramming:
      return "PROGRAMMING";
    case UpdatePhase::kInstalling:
      return "N32 INSTALL";
    case UpdatePhase::kVerifying:
      return "VERIFYING";
    case UpdatePhase::kRebooting:
      return "REBOOTING";
    case UpdatePhase::kComplete:
      return "COMPLETE";
    case UpdatePhase::kFailed:
      return "FAILED";
    default:
      return "WAITING";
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
                                  const char* page_number,
                                  uint32_t header_text_color)
{
  lv_obj_t* page = lv_obj_create(nullptr);
  lv_obj_set_size(page, 160, 80);
  lv_obj_set_style_bg_color(page, lv_color_hex(kPageBackground), 0);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(page, 0, 0);
  lv_obj_set_style_pad_all(page, 0, 0);
  lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* header = lv_obj_create(page);
  lv_obj_set_pos(header, 0, 0);
  lv_obj_set_size(header, 160, 18);
  lv_obj_set_style_bg_color(header, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(header, 0, 0);
  lv_obj_set_style_radius(header, 0, 0);
  lv_obj_set_style_pad_all(header, 0, 0);
  AddLabel(header, 4, 2, title, header_text_color, &lv_font_montserrat_12);

  AddLabel(page, 142, 4, page_number, header_text_color, &lv_font_montserrat_10);
  return page;
}

lv_obj_t* UiDashboard::AddCard(lv_obj_t* parent, int x, int y, int width, int height,
                               uint32_t fill, uint32_t border)
{
  lv_obj_t* card = lv_obj_create(parent);
  lv_obj_set_pos(card, x, y);
  lv_obj_set_size(card, width, height);
  lv_obj_set_style_bg_color(card, lv_color_hex(fill), 0);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(card, lv_color_hex(border), 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_radius(card, 6, 0);
  lv_obj_set_style_pad_all(card, 0, 0);
  lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
  return card;
}

void UiDashboard::BuildUi()
{
  boot_screen_ = lv_obj_create(nullptr);
  lv_obj_set_size(boot_screen_, 160, 80);
  lv_obj_set_style_bg_color(boot_screen_, lv_color_hex(kBackground), 0);
  lv_obj_set_style_bg_opa(boot_screen_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(boot_screen_, 0, 0);
  lv_obj_set_style_pad_all(boot_screen_, 0, 0);
  lv_obj_set_scrollbar_mode(boot_screen_, LV_SCROLLBAR_MODE_OFF);

  static lv_image_dsc_t boot_gif_dsc = {};
  boot_gif_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  boot_gif_dsc.header.cf = LV_COLOR_FORMAT_RAW;
  boot_gif_dsc.header.w = 0;
  boot_gif_dsc.header.h = 0;
  boot_gif_dsc.data_size =
      static_cast<uint32_t>(boot_animation_gif_end - boot_animation_gif_start);
  boot_gif_dsc.data = boot_animation_gif_start;
  boot_gif_ = lv_gif_create(boot_screen_);
  lv_gif_set_color_format(boot_gif_, LV_COLOR_FORMAT_RGB565);
  lv_gif_set_src(boot_gif_, &boot_gif_dsc);
  lv_obj_set_size(boot_gif_, 160, 80);
  lv_obj_set_pos(boot_gif_, 0, 0);

  pages_[0] = CreatePage("DEVICE", kBlue, "1/4", kWhite);
  lv_obj_t* board = AddCard(pages_[0], 4, 22, 74, 25, kBlueCard, kBlueBorder);
  AddLabel(board, 5, 2, "BOARD", kMuted);
  AddLabel(board, 5, 12, "HZ-DAP", kText, &lv_font_montserrat_12);
  lv_obj_t* link = AddCard(pages_[0], 82, 22, 74, 25, kBlueCard, kBlueBorder);
  AddLabel(link, 5, 2, "CLIENTS", kMuted);
  wifi_label_ = AddLabel(link, 5, 12, "0", kBlue, &lv_font_montserrat_12);
  lv_obj_t* battery =
      AddCard(pages_[0], 4, 51, 152, 25, kBlueCard, kBlueBorder);
  AddLabel(battery, 5, 2, "BATTERY", kMuted);
  battery_label_ = AddLabel(battery, 122, 2, "--%", kOrangeText,
                            &lv_font_montserrat_12);
  battery_bar_ = lv_bar_create(battery);
  lv_obj_set_pos(battery_bar_, 5, 17);
  lv_obj_set_size(battery_bar_, 142, 5);
  lv_bar_set_range(battery_bar_, 0, 100);
  lv_bar_set_value(battery_bar_, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(battery_bar_, lv_color_hex(kBarTrack), 0);
  lv_obj_set_style_bg_color(battery_bar_, lv_color_hex(kGreen), LV_PART_INDICATOR);
  lv_obj_set_style_radius(battery_bar_, 3, 0);
  lv_obj_set_style_radius(battery_bar_, 3, LV_PART_INDICATOR);

  pages_[1] = CreatePage("NETWORK", kOrange, "2/4", kWhite);
  lv_obj_t* hotspot =
      AddCard(pages_[1], 4, 22, 74, 54, kOrangeCard, kOrangeBorder);
  AddLabel(hotspot, 5, 2, "HOTSPOT", kMuted);
  AddLabel(hotspot, 5, 13, "HZ-DAP", kText);
  AddLabel(hotspot, 5, 29, "PASSWORD", kMuted);
  AddLabel(hotspot, 5, 40, "12345678", kText, &lv_font_montserrat_12);
  lv_obj_t* address =
      AddCard(pages_[1], 82, 22, 74, 25, kOrangeCard, kOrangeBorder);
  AddLabel(address, 5, 2, "IP ADDRESS", kMuted);
  AddLabel(address, 5, 12, "192.168.4.1", kBlue);
  lv_obj_t* web =
      AddCard(pages_[1], 82, 51, 74, 25, kOrangeCard, kOrangeBorder);
  AddLabel(web, 5, 2, "TERMINAL", kMuted);
  AddLabel(web, 5, 12, "TCP 3334", kText, &lv_font_montserrat_12);

  pages_[2] = CreatePage("INTERFACES", kPink, "3/4", kWhite);
  lv_obj_t* uart = AddCard(pages_[2], 4, 22, 74, 25, kPinkCard, kPinkBorder);
  AddLabel(uart, 5, 2, "UART", kMuted);
  AddLabel(uart, 5, 12, "TCP 23", kText, &lv_font_montserrat_12);
  lv_obj_t* dap = AddCard(pages_[2], 82, 22, 74, 25, kPinkCard, kPinkBorder);
  AddLabel(dap, 5, 2, "SWD / DAP", kMuted);
  AddLabel(dap, 5, 12, "TCP 3241", kPinkText, &lv_font_montserrat_12);
  lv_obj_t* usb = AddCard(pages_[2], 4, 51, 74, 25, kPinkCard, kPinkBorder);
  AddLabel(usb, 5, 2, "USB DATA", kMuted);
  AddLabel(usb, 5, 12, "TCP 3335", kText, &lv_font_montserrat_12);
  lv_obj_t* ota = AddCard(pages_[2], 82, 51, 74, 25, kPinkCard, kPinkBorder);
  AddLabel(ota, 5, 2, "USB OTA", kMuted);
  AddLabel(ota, 5, 12, "TCP 3336", kPinkText, &lv_font_montserrat_12);

  pages_[3] = CreatePage("MEMORY", kLightGreen, "4/4", kDarkGreen);
  lv_obj_t* internal =
      AddCard(pages_[3], 4, 22, 74, 25, kGreenCard, kGreenBorder);
  AddLabel(internal, 5, 2, "INTERNAL", kMuted);
  heap_label_ = AddLabel(internal, 5, 12, "--", kText, &lv_font_montserrat_12);
  lv_obj_t* psram =
      AddCard(pages_[3], 82, 22, 74, 25, kGreenCard, kGreenBorder);
  AddLabel(psram, 5, 2, "PSRAM", kMuted);
  psram_label_ = AddLabel(psram, 5, 12, "--", kText, &lv_font_montserrat_12);
  lv_obj_t* uptime =
      AddCard(pages_[3], 4, 51, 152, 25, kGreenCard, kGreenBorder);
  AddLabel(uptime, 5, 2, "UPTIME", kMuted);
  uptime_label_ = AddLabel(uptime, 5, 12, "--", kText, &lv_font_montserrat_12);

  pages_[kUpdatePage] = CreatePage("N32 UPDATE", kOrange, "LIVE", kWhite);
  update_mode_label_ =
      AddLabel(pages_[kUpdatePage], 5, 21, "N32 UPDATE", kMuted);
  update_percent_label_ =
      AddLabel(pages_[kUpdatePage], 116, 18, "0%", kText, &lv_font_montserrat_14);
  update_bar_ = lv_bar_create(pages_[kUpdatePage]);
  lv_obj_set_pos(update_bar_, 5, 39);
  lv_obj_set_size(update_bar_, 150, 13);
  lv_bar_set_range(update_bar_, 0, 100);
  lv_bar_set_value(update_bar_, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(update_bar_, lv_color_hex(kBarTrack), 0);
  lv_obj_set_style_bg_color(update_bar_, lv_color_hex(kOrange), LV_PART_INDICATOR);
  lv_obj_set_style_radius(update_bar_, 6, 0);
  lv_obj_set_style_radius(update_bar_, 6, LV_PART_INDICATOR);
  update_phase_label_ =
      AddLabel(pages_[kUpdatePage], 5, 56, "WAITING", kText,
               &lv_font_montserrat_12);
  update_bytes_label_ =
      AddLabel(pages_[kUpdatePage], 5, 68, "--", kMuted);
}

void UiDashboard::ShowPage(uint8_t index)
{
  lv_obj_t* previous_page = lv_screen_active();
  lv_screen_load_anim(pages_[index], LV_SCR_LOAD_ANIM_OVER_LEFT, kAnimationPeriodMs, 0,
                      false);

  if (lv_anim_t* next_anim = lv_anim_get(pages_[index], nullptr))
  {
    lv_anim_set_path_cb(next_anim, lv_anim_path_ease_in_out);
  }
  if (lv_anim_t* previous_anim = lv_anim_get(previous_page, nullptr))
  {
    lv_anim_set_path_cb(previous_anim, lv_anim_path_ease_in_out);
  }
}

void UiDashboard::OnPageTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  self->page_ = static_cast<uint8_t>((self->page_ + 1U) % kAutoPageCount);
  self->ShowPage(self->page_);
}

void UiDashboard::OnDataTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  self->UpdateData();
}

void UiDashboard::OnUpdateTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  self->UpdateFirmwarePage();
}

void UiDashboard::OnBootTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  lv_gif_set_src(self->boot_gif_, nullptr);
  lv_screen_load(self->pages_[0]);
  lv_obj_delete_async(self->boot_screen_);
  self->boot_screen_ = nullptr;
  self->boot_gif_ = nullptr;
  self->boot_timer_ = nullptr;
  lv_timer_delete(timer);
  lv_timer_resume(self->page_timer_);
}

void UiDashboard::UpdateData()
{
  char text[32];
  wifi_sta_list_t clients{};
  if (esp_wifi_ap_get_sta_list(&clients) != ESP_OK)
  {
    clients.num = 0;
  }
  std::snprintf(text, sizeof(text), "%u", clients.num);
  lv_label_set_text(wifi_label_, text);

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

void UiDashboard::UpdateFirmwarePage()
{
  N32UpdateStatus::Tick();
  const N32UpdateSnapshot status = N32UpdateStatus::Get();
  if (!status.has_status)
  {
    return;
  }

  const uint32_t now = TickMs();
  if (status.generation != update_generation_)
  {
    update_generation_ = status.generation;
    update_page_visible_ = true;
    update_release_ms_ = 0;
    lv_timer_pause(page_timer_);
    if (lv_screen_active() != pages_[kUpdatePage])
    {
      ShowPage(kUpdatePage);
    }
  }

  if (!update_page_visible_)
  {
    return;
  }

  char text[48];
  const bool ota = status.mode == UpdateMode::kUsbOta;
  if (ota && status.phase == UpdatePhase::kInstalling)
  {
    lv_label_set_text(update_mode_label_, "USB OTA  STEP 2/2");
  }
  else if (ota && status.phase == UpdatePhase::kComplete)
  {
    lv_label_set_text(update_mode_label_, "USB OTA  DONE");
  }
  else if (ota)
  {
    lv_label_set_text(update_mode_label_, "USB OTA  STEP 1/2");
  }
  else
  {
    lv_label_set_text(update_mode_label_, UpdateModeText(status.mode));
  }
  const char* phase_text = UpdatePhaseText(status.phase);
  if (ota && status.phase == UpdatePhase::kProgramming)
  {
    phase_text = "DOWNLOADING";
  }
  else if (ota && status.phase == UpdatePhase::kComplete)
  {
    phase_text = "OK";
  }
  lv_label_set_text(update_phase_label_, phase_text);
  if (ota && status.phase == UpdatePhase::kComplete)
  {
    lv_label_set_text(update_percent_label_, "OK");
  }
  else
  {
    std::snprintf(text, sizeof(text), "%u%%", status.percent);
    lv_label_set_text(update_percent_label_, text);
  }
  lv_bar_set_value(update_bar_, status.percent, LV_ANIM_OFF);

  if (ota && status.phase == UpdatePhase::kInstalling && status.total != 0U)
  {
    std::snprintf(text, sizeof(text), "%.1f / %.1f s", status.done / 1000.0,
                  status.total / 1000.0);
  }
  else if (status.total != 0U)
  {
    std::snprintf(text, sizeof(text), "%.1f / %.1f KiB", status.done / 1024.0,
                  status.total / 1024.0);
  }
  else
  {
    std::snprintf(text, sizeof(text), "%u B", static_cast<unsigned>(status.done));
  }
  lv_label_set_text(update_bytes_label_, text);

  const uint32_t color =
      status.phase == UpdatePhase::kFailed ? kRed
      : status.phase == UpdatePhase::kComplete ? kGreen
                                               : kOrange;
  if (color != update_bar_color_)
  {
    update_bar_color_ = color;
    lv_obj_set_style_bg_color(update_bar_, lv_color_hex(color), LV_PART_INDICATOR);
  }

  if (!status.active)
  {
    if (update_release_ms_ == 0U)
    {
      update_release_ms_ = now + kUpdateResultHoldMs;
    }
    else if (static_cast<int32_t>(now - update_release_ms_) >= 0)
    {
      update_page_visible_ = false;
      update_release_ms_ = 0U;
      page_ = 0U;
      ShowPage(page_);
      lv_timer_reset(page_timer_);
      lv_timer_resume(page_timer_);
    }
  }
  else
  {
    update_release_ms_ = 0U;
  }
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
  display_driver_ = lv_display_create(160, 80);
  if (display_driver_ == nullptr)
  {
    ESP_LOGE(kTag, "LVGL display allocation failed");
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  lv_display_set_color_format(display_driver_, LV_COLOR_FORMAT_RGB565_SWAPPED);
  lv_display_set_buffers(display_driver_, draw_buffer_, nullptr, sizeof(draw_buffer_),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(display_driver_, &UiDashboard::Flush);
  lv_display_set_user_data(display_driver_, this);
  lv_display_set_default(display_driver_);

  BuildUi();
  UpdateData();
  lv_screen_load(boot_screen_);
  page_timer_ = lv_timer_create(&UiDashboard::OnPageTimer, kPagePeriodMs, this);
  lv_timer_pause(page_timer_);
  data_timer_ = lv_timer_create(&UiDashboard::OnDataTimer, kDataPeriodMs, this);
  update_timer_ =
      lv_timer_create(&UiDashboard::OnUpdateTimer, kUpdateTimerPeriodMs, this);
  boot_timer_ = lv_timer_create(&UiDashboard::OnBootTimer, kBootAnimationMs, this);
  ESP_LOGI(kTag, "LVGL dashboard ready");

  for (;;)
  {
    const uint32_t wait_ms = lv_timer_handler();
    vTaskDelay(pdMS_TO_TICKS(
        wait_ms > kHandlerMaxSleepMs
            ? kHandlerMaxSleepMs
            : (wait_ms == 0U ? 1U : wait_ms)));
  }
}

}  // namespace XrDap
