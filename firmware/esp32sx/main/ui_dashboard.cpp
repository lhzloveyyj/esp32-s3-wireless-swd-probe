// SPDX-License-Identifier: Apache-2.0
#include "ui_dashboard.hpp"

#include <cstdio>

#include "config.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "n32_update_status.hpp"
#include "st7789_display.hpp"
#include "touch_cst816d.hpp"
#include "wifi_sta.hpp"

extern "C" const uint8_t boot_animation_gif_start[]
    asm("_binary_boot_animation_gif_start");
extern "C" const uint8_t boot_animation_gif_end[]
    asm("_binary_boot_animation_gif_end");

namespace XrDap
{
namespace
{
constexpr char kTag[] = "ui";
constexpr uint32_t kStackSize = 16 * 1024;
constexpr unsigned kPriority = 6;
constexpr uint32_t kDataPeriodMs = 1000;
constexpr uint32_t kTouchPeriodMs = 20;
constexpr uint32_t kAnimationPeriodMs = 300;
constexpr uint32_t kHandlerMaxSleepMs = 2;
constexpr uint8_t kAutoPageCount = 4;
constexpr uint8_t kUpdatePage = 4;
constexpr int kDisplayWidth = Config::kDisplayWidth;
constexpr int kDisplayHeight = Config::kDisplayHeight;
constexpr uint32_t kUpdateTimerPeriodMs = 100;
constexpr uint32_t kUpdateResultHoldMs = 2000;
constexpr uint32_t kBootAnimationMs = 2200;
constexpr uint32_t kBackground = 0x151E18;
constexpr uint32_t kHeader = 0x0E1610;
constexpr uint32_t kInk = 0xEFF4EB;
constexpr uint32_t kDim = 0xAAB7A7;
constexpr uint32_t kAccent = 0xD4F36C;
constexpr uint32_t kSurface = 0x202922;
constexpr uint32_t kEdge = 0x374437;
constexpr uint32_t kHairline = 0x304030;
constexpr uint32_t kIndicatorDim = 0x4C5C4B;
constexpr uint32_t kPrimarySurface = 0x2A361F;
constexpr uint32_t kPrimaryEdge = 0x607746;
constexpr uint32_t kPrimaryInk = 0xDBEAAE;
constexpr uint32_t kRed = 0xE5485B;
constexpr uint32_t kPhysicalFlashBytes = 16U * 1024U * 1024U;
constexpr uint32_t kPartitionsEnd = 0x217000U;

adc_oneshot_unit_handle_t voltage_adc_ = nullptr;
adc_cali_handle_t voltage_cali_ = nullptr;
bool voltage_adc_ready_ = false;

void AddRectangle(lv_obj_t* parent, int x, int y, int width, int height,
                  uint32_t color, int radius = 0)
{
  lv_obj_t* object = lv_obj_create(parent);
  lv_obj_set_pos(object, x, y);
  lv_obj_set_size(object, width, height);
  lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(object, 0, 0);
  lv_obj_set_style_radius(object, radius, 0);
  lv_obj_set_style_pad_all(object, 0, 0);
  lv_obj_set_scrollbar_mode(object, LV_SCROLLBAR_MODE_OFF);
}

void AlignLabelRight(lv_obj_t* label, int width, int right, int y)
{
  lv_obj_set_width(label, width);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_align(label, LV_ALIGN_TOP_RIGHT, -right, y);
}

void AddNetworkRow(lv_obj_t* page, int y, const char* key, const char* value)
{
  AddRectangle(page, 10, y, 300, 1, kHairline);
  lv_obj_t* key_label = lv_label_create(page);
  lv_label_set_text(key_label, key);
  lv_obj_set_pos(key_label, 12, y + 5);
  lv_obj_set_style_text_color(key_label, lv_color_hex(kDim), 0);
  lv_obj_set_style_text_font(key_label, &lv_font_montserrat_10, 0);

  lv_obj_t* value_label = lv_label_create(page);
  lv_label_set_text(value_label, value);
  lv_obj_set_style_text_color(value_label, lv_color_hex(kInk), 0);
  lv_obj_set_style_text_font(value_label, &lv_font_montserrat_10, 0);
  AlignLabelRight(value_label, 180, 12, y + 4);
}

void AddWifiIcon(lv_obj_t* page, int x, int y)
{
  static const lv_point_precise_t outer[] = {
      {0, 8}, {6, 2}, {14, 0}, {22, 2}, {28, 8},
  };
  static const lv_point_precise_t middle[] = {
      {6, 12}, {10, 8}, {14, 6}, {18, 8}, {22, 12},
  };
  const lv_point_precise_t* arcs[] = {outer, middle};
  for (int i = 0; i < 2; ++i)
  {
    lv_obj_t* line = lv_line_create(page);
    lv_line_set_points(line, arcs[i], 5);
    lv_obj_set_style_line_color(line, lv_color_hex(kAccent), 0);
    lv_obj_set_style_line_width(line, 2, 0);
    lv_obj_set_style_line_rounded(line, true, 0);
    lv_obj_set_pos(line, x, y);
  }
  AddRectangle(page, x + 12, y + 17, 4, 4, kAccent, 2);
}

void AddFlashIcon(lv_obj_t* parent, int x, int y)
{
  lv_obj_t* flash = lv_obj_create(parent);
  lv_obj_set_pos(flash, x, y);
  lv_obj_set_size(flash, 18, 18);
  lv_obj_set_style_bg_opa(flash, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_color(flash, lv_color_hex(kDim), 0);
  lv_obj_set_style_border_width(flash, 2, 0);
  lv_obj_set_style_radius(flash, 2, 0);
  lv_obj_set_style_pad_all(flash, 0, 0);
  AddRectangle(flash, 4, 4, 8, 2, kDim);
  AddRectangle(flash, 4, 12, 8, 2, kDim);
}

void AddChipIcon(lv_obj_t* parent, int x, int y)
{
  lv_obj_t* badge = lv_obj_create(parent);
  lv_obj_set_pos(badge, x, y);
  lv_obj_set_size(badge, 52, 46);
  lv_obj_set_style_bg_color(badge, lv_color_hex(kPrimarySurface), 0);
  lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(badge, lv_color_hex(kPrimaryEdge), 0);
  lv_obj_set_style_border_width(badge, 2, 0);
  lv_obj_set_style_radius(badge, 6, 0);
  lv_obj_set_style_pad_all(badge, 0, 0);
  lv_obj_set_scrollbar_mode(badge, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* die = lv_obj_create(badge);
  lv_obj_set_pos(die, 16, 12);
  lv_obj_set_size(die, 20, 20);
  lv_obj_set_style_bg_opa(die, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_color(die, lv_color_hex(kAccent), 0);
  lv_obj_set_style_border_width(die, 2, 0);
  lv_obj_set_style_radius(die, 2, 0);
  lv_obj_set_style_pad_all(die, 0, 0);
  AddRectangle(die, 4, 4, 12, 2, kAccent);
  AddRectangle(die, 4, 8, 12, 2, kAccent);
  AddRectangle(die, 4, 12, 12, 2, kAccent);
  AddRectangle(badge, 10, 16, 6, 2, kAccent);
  AddRectangle(badge, 36, 16, 6, 2, kAccent);
  AddRectangle(badge, 10, 26, 6, 2, kAccent);
  AddRectangle(badge, 36, 26, 6, 2, kAccent);
}

uint32_t TickMs()
{
  return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

bool InitVoltageAdc()
{
  adc_oneshot_unit_init_cfg_t unit_config = {};
  unit_config.unit_id = ADC_UNIT_1;
  unit_config.ulp_mode = ADC_ULP_MODE_DISABLE;
  if (adc_oneshot_new_unit(&unit_config, &voltage_adc_) != ESP_OK)
  {
    voltage_adc_ = nullptr;
    return false;
  }

  adc_oneshot_chan_cfg_t channel_config = {};
  channel_config.atten = ADC_ATTEN_DB_12;
  channel_config.bitwidth = ADC_BITWIDTH_DEFAULT;
  if (adc_oneshot_config_channel(
          voltage_adc_, static_cast<adc_channel_t>(Config::kAdcVoltageChannel),
          &channel_config) != ESP_OK)
  {
    adc_oneshot_del_unit(voltage_adc_);
    voltage_adc_ = nullptr;
    return false;
  }

  adc_cali_curve_fitting_config_t calibration_config = {};
  calibration_config.unit_id = ADC_UNIT_1;
  calibration_config.chan = static_cast<adc_channel_t>(Config::kAdcVoltageChannel);
  calibration_config.atten = ADC_ATTEN_DB_12;
  calibration_config.bitwidth = ADC_BITWIDTH_DEFAULT;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  if (adc_cali_create_scheme_curve_fitting(&calibration_config, &voltage_cali_) != ESP_OK)
  {
    voltage_cali_ = nullptr;
  }
#endif
  return true;
}

uint32_t ReadVoltageMillivolts()
{
  if (!voltage_adc_ready_)
  {
    voltage_adc_ready_ = InitVoltageAdc();
    if (!voltage_adc_ready_)
    {
      return 0;
    }
  }

  int total = 0;
  constexpr int kSamples = 8;
  for (int sample = 0; sample < kSamples; ++sample)
  {
    int raw = 0;
    if (adc_oneshot_read(voltage_adc_,
                         static_cast<adc_channel_t>(Config::kAdcVoltageChannel),
                         &raw) != ESP_OK)
    {
      return 0;
    }
    total += raw;
  }
  const int average_raw = total / kSamples;

  int millivolts = average_raw * 3300 / 4095;
  if (voltage_cali_ != nullptr)
  {
    (void)adc_cali_raw_to_voltage(voltage_cali_, average_raw, &millivolts);
  }
  return static_cast<uint32_t>(millivolts * Config::kAdcVoltageScale);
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

UiDashboard::UiDashboard(St7789Display& display, Cst816dTouch& touch)
    : display_(display), touch_(touch)
{
}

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
  lv_obj_set_style_text_font(label, font != nullptr ? font : &lv_font_montserrat_8, 0);
  return label;
}

lv_obj_t* UiDashboard::CreatePage(const char* title, uint8_t page_index)
{
  lv_obj_t* page = lv_obj_create(nullptr);
  lv_obj_set_size(page, kDisplayWidth, kDisplayHeight);
  lv_obj_set_style_bg_color(page, lv_color_hex(kBackground), 0);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(page, 0, 0);
  lv_obj_set_style_pad_all(page, 0, 0);
  lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* header = lv_obj_create(page);
  lv_obj_set_pos(header, 0, 0);
  lv_obj_set_size(header, kDisplayWidth, 26);
  lv_obj_set_style_bg_color(header, lv_color_hex(kHeader), 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(header, lv_color_hex(kHairline), 0);
  lv_obj_set_style_border_width(header, 1, 0);
  lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_radius(header, 0, 0);
  lv_obj_set_style_pad_all(header, 0, 0);
  lv_obj_set_scrollbar_mode(header, LV_SCROLLBAR_MODE_OFF);
  AddLabel(header, 12, 6, title, kInk, &lv_font_montserrat_12);

  if (page_index < kAutoPageCount)
  {
    constexpr int kActiveWidth = 18;
    constexpr int kInactiveWidth = 8;
    constexpr int kIndicatorGap = 3;
    constexpr int kIndicatorCount = kAutoPageCount;
    int total_width = (kIndicatorCount - 1) * kInactiveWidth + kActiveWidth +
                      (kIndicatorCount - 1) * kIndicatorGap;
    int x = kDisplayWidth - 12 - total_width;
    for (uint8_t index = 0; index < kAutoPageCount; ++index)
    {
      const int width = index == page_index ? kActiveWidth : kInactiveWidth;
      AddRectangle(header, x, 11, width, 4,
                   index == page_index ? kAccent : kIndicatorDim, 1);
      x += width + kIndicatorGap;
    }
  }
  else
  {
    lv_obj_t* live =
        AddLabel(header, 0, 6, "LIVE", kAccent, &lv_font_montserrat_10);
    AlignLabelRight(live, 40, 12, 6);
  }
  return page;
}

lv_obj_t* UiDashboard::AddCard(lv_obj_t* parent, int x, int y, int width, int height,
                               bool primary)
{
  lv_obj_t* card = lv_obj_create(parent);
  lv_obj_set_pos(card, x, y);
  lv_obj_set_size(card, width, height);
  lv_obj_set_style_bg_color(card, lv_color_hex(primary ? kPrimarySurface : kSurface), 0);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(card, lv_color_hex(primary ? kPrimaryEdge : kEdge), 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_radius(card, 3, 0);
  lv_obj_set_style_pad_all(card, 0, 0);
  lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
  return card;
}

void UiDashboard::BuildUi()
{
  boot_screen_ = lv_obj_create(nullptr);
  lv_obj_set_size(boot_screen_, kDisplayWidth, kDisplayHeight);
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
  lv_obj_set_size(boot_gif_, kDisplayWidth, 160);
  lv_obj_set_pos(boot_gif_, 0, 6);
  lv_gif_set_src(boot_gif_, &boot_gif_dsc);
  lv_image_set_inner_align(boot_gif_, LV_IMAGE_ALIGN_CONTAIN);

  pages_[0] = CreatePage("DEVICE", 0);
  AddLabel(pages_[0], 12, 34, "BOARD", kDim, &lv_font_montserrat_10);
  AddLabel(pages_[0], 12, 49, "HZ-DAP", kInk, &lv_font_montserrat_18);
  AddLabel(pages_[0], 12, 76, "WIRELESS SWD PROBE", kAccent,
           &lv_font_montserrat_10);
  AddChipIcon(pages_[0], 258, 38);

  lv_obj_t* clients = AddCard(pages_[0], 10, 94, 147, 66);
  AddLabel(clients, 12, 10, "CLIENTS", kDim, &lv_font_montserrat_10);
  wifi_label_ = AddLabel(clients, 12, 27, "0", kAccent, &lv_font_montserrat_18);
  lv_obj_t* voltage = AddCard(pages_[0], 163, 94, 147, 66);
  AddLabel(voltage, 12, 10, "VOLTAGE", kDim, &lv_font_montserrat_10);
  voltage_label_ =
      AddLabel(voltage, 12, 27, "-- V", kInk, &lv_font_montserrat_18);

  pages_[1] = CreatePage("NETWORK", 1);
  lv_obj_t* ip = AddCard(pages_[1], 10, 32, 300, 52);
  AddLabel(ip, 12, 9, "IP ADDRESS", kDim, &lv_font_montserrat_10);
  AddLabel(ip, 12, 24, "192.168.4.1", kAccent, &lv_font_montserrat_18);
  AddWifiIcon(ip, 264, 14);
  AddNetworkRow(pages_[1], 91, "HOTSPOT", "HZ-DAP");
  AddNetworkRow(pages_[1], 113, "PASSWORD", "12345678");
  AddNetworkRow(pages_[1], 135, "TERMINAL", "TCP 3334");

  pages_[2] = CreatePage("INTERFACES", 2);
  lv_obj_t* dap = AddCard(pages_[2], 10, 32, 146, 60, true);
  AddLabel(dap, 8, 8, "SWD / DAP", kPrimaryInk, &lv_font_montserrat_10);
  AddLabel(dap, 8, 36, "TCP", kDim, &lv_font_montserrat_10);
  AddLabel(dap, 46, 29, "3241", kAccent, &lv_font_montserrat_18);
  lv_obj_t* uart = AddCard(pages_[2], 164, 32, 146, 60);
  AddLabel(uart, 8, 8, "UART", kDim, &lv_font_montserrat_10);
  AddLabel(uart, 8, 36, "TCP", kDim, &lv_font_montserrat_10);
  AddLabel(uart, 46, 29, "23", kInk, &lv_font_montserrat_18);
  lv_obj_t* usb = AddCard(pages_[2], 10, 100, 146, 60);
  AddLabel(usb, 8, 8, "USB DATA", kDim, &lv_font_montserrat_10);
  AddLabel(usb, 8, 36, "TCP", kDim, &lv_font_montserrat_10);
  AddLabel(usb, 46, 29, "3335", kInk, &lv_font_montserrat_18);
  lv_obj_t* ota = AddCard(pages_[2], 164, 100, 146, 60);
  AddLabel(ota, 8, 8, "USB OTA", kDim, &lv_font_montserrat_10);
  AddLabel(ota, 8, 36, "TCP", kDim, &lv_font_montserrat_10);
  AddLabel(ota, 46, 29, "3336", kInk, &lv_font_montserrat_18);

  pages_[3] = CreatePage("MEMORY", 3);
  lv_obj_t* internal = AddCard(pages_[3], 10, 32, 146, 60);
  AddLabel(internal, 8, 9, "INTERNAL", kDim, &lv_font_montserrat_10);
  heap_label_ = AddLabel(internal, 8, 25, "--", kInk, &lv_font_montserrat_18);
  AddLabel(internal, 78, 35, "KB", kDim, &lv_font_montserrat_10);
  lv_obj_t* psram = AddCard(pages_[3], 164, 32, 146, 60);
  AddLabel(psram, 8, 9, "PSRAM", kDim, &lv_font_montserrat_10);
  psram_label_ =
      AddLabel(psram, 8, 25, "--", kAccent, &lv_font_montserrat_18);
  AddLabel(psram, 92, 35, "MB", kDim, &lv_font_montserrat_10);
  lv_obj_t* flash = AddCard(pages_[3], 10, 100, 300, 60);
  AddFlashIcon(flash, 12, 12);
  AddLabel(flash, 38, 9, "FLASH REMAINING", kDim, &lv_font_montserrat_10);
  char flash_text[16] = "-- MB";
  const uint32_t flash_bytes = kPhysicalFlashBytes - kPartitionsEnd;
  std::snprintf(flash_text, sizeof(flash_text), "%.1f MB",
                flash_bytes / (1024.0 * 1024.0));
  flash_label_ =
      AddLabel(flash, 0, 26, flash_text, kInk, &lv_font_montserrat_18);
  AlignLabelRight(flash_label_, 150, 12, 26);

  pages_[kUpdatePage] = CreatePage("N32 UPDATE", kUpdatePage);
  lv_obj_t* progress = AddCard(pages_[kUpdatePage], 10, 32, 300, 128);
  update_mode_label_ =
      AddLabel(progress, 12, 10, "N32 UPDATE", kDim, &lv_font_montserrat_12);
  update_percent_label_ =
      AddLabel(progress, 0, 8, "0%", kAccent, &lv_font_montserrat_18);
  AlignLabelRight(update_percent_label_, 80, 12, 7);
  update_bar_ = lv_bar_create(progress);
  lv_obj_set_pos(update_bar_, 12, 44);
  lv_obj_set_size(update_bar_, 276, 16);
  lv_bar_set_range(update_bar_, 0, 100);
  lv_bar_set_value(update_bar_, 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(update_bar_, lv_color_hex(0x293229), 0);
  lv_obj_set_style_bg_color(update_bar_, lv_color_hex(kAccent), LV_PART_INDICATOR);
  lv_obj_set_style_radius(update_bar_, 8, 0);
  lv_obj_set_style_radius(update_bar_, 8, LV_PART_INDICATOR);
  update_phase_label_ =
      AddLabel(progress, 12, 78, "WAITING", kInk, &lv_font_montserrat_12);
  update_bytes_label_ = AddLabel(progress, 0, 79, "--", kDim,
                                 &lv_font_montserrat_12);
  AlignLabelRight(update_bytes_label_, 180, 12, 79);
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

void UiDashboard::OnTouchTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  if (self->boot_screen_ != nullptr || self->update_page_visible_)
  {
    return;
  }
  const TouchEvent event = self->touch_.Poll();
  if (event.gesture == TouchGesture::kSwipeLeft)
  {
    self->NavigatePage(1);
  }
  else if (event.gesture == TouchGesture::kSwipeRight)
  {
    self->NavigatePage(-1);
  }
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
}

void UiDashboard::NavigatePage(int delta)
{
  if (boot_screen_ != nullptr || update_page_visible_)
  {
    return;
  }
  const int next =
      (static_cast<int>(page_) + delta + kAutoPageCount) % kAutoPageCount;
  page_ = static_cast<uint8_t>(next);
  ShowPage(page_);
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
  std::snprintf(text, sizeof(text), "%u", heap_free / 1024U);
  lv_label_set_text(heap_label_, text);

  const unsigned psram_free = static_cast<unsigned>(
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  std::snprintf(text, sizeof(text), "%.1f", psram_free / (1024.0 * 1024.0));
  lv_label_set_text(psram_label_, text);

  const uint32_t voltage_mv = ReadVoltageMillivolts();
  if (voltage_mv == 0)
  {
    lv_label_set_text(voltage_label_, "-- V");
  }
  else
  {
    std::snprintf(text, sizeof(text), "%.2f V", voltage_mv / 1000.0);
    lv_label_set_text(voltage_label_, text);
  }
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
      status.phase == UpdatePhase::kFailed ? kRed : kAccent;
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
  display_driver_ = lv_display_create(kDisplayWidth, kDisplayHeight);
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
  data_timer_ = lv_timer_create(&UiDashboard::OnDataTimer, kDataPeriodMs, this);
  update_timer_ =
      lv_timer_create(&UiDashboard::OnUpdateTimer, kUpdateTimerPeriodMs, this);
  touch_timer_ = lv_timer_create(&UiDashboard::OnTouchTimer, kTouchPeriodMs, this);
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
