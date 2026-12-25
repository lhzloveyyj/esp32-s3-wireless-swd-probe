// SPDX-License-Identifier: Apache-2.0
#include "ui_dashboard.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config.hpp"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "n32_update_status.hpp"
#include "probe_info.hpp"
#include "st7789_display.hpp"
#include "ui_assets/hz_dap_assets.hpp"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "ui";
constexpr uint32_t kStackSize = 16 * 1024;
constexpr unsigned kPriority = 6;
constexpr uint32_t kDataPeriodMs = 1000;
constexpr uint32_t kUpdateTimerPeriodMs = 100;
constexpr uint32_t kTouchPeriodMs = 20;
constexpr uint32_t kPasswordRevealMs = 10000;
constexpr uint32_t kHandlerMaxSleepMs = 2;
constexpr int kDisplayWidth = Config::kDisplayWidth;
constexpr int kDisplayHeight = Config::kDisplayHeight;
constexpr int kBootTrackX = 44;
constexpr int kBootTrackY = 96;
constexpr int kBootTrackWidth = 232;
constexpr int kBootDotSize = 6;

constexpr uint32_t kBackground = 0x080E16;
constexpr uint32_t kForeground = 0xF4F8FF;
constexpr uint32_t kSubtext = 0xB0C0D4;
constexpr uint32_t kTile = 0x172331;
constexpr uint32_t kLine = 0x273747;
constexpr uint32_t kMint = 0x55F1C3;
constexpr uint32_t kBlue = 0x5FBCFF;
constexpr uint32_t kPurple = 0xBA9BFF;
constexpr uint32_t kOrange = 0xFFB45F;
constexpr uint32_t kRed = 0xE5485B;
constexpr uint32_t kPhysicalFlashBytes = 16U * 1024U * 1024U;
constexpr uint32_t kPartitionsEnd = 0x217000U;
portMUX_TYPE locked_client_lock = portMUX_INITIALIZER_UNLOCKED;
uint8_t locked_client_mac[6] = {};
bool locked_client_valid = false;
constexpr char kLockNvsNamespace[] = "xrdap_lock";
constexpr char kLockedMacKey[] = "locked_mac";
constexpr uint32_t kLockStorageStack = 4096;

struct LockStorageRequest
{
  uint8_t mac[6];
  bool valid;
};

QueueHandle_t lock_storage_queue = nullptr;

constexpr const char* kPortTitles[3] = {
    "SWD / DAP",
    "UART1 DATA",
    "UART2 CONSOLE",
};
constexpr const char* kPortValues[3] = {
    "3241",
    "3335",
    "23",
};

bool ClientShouldBeRejected(const uint8_t mac[6])
{
  portENTER_CRITICAL(&locked_client_lock);
  const bool reject =
      locked_client_valid && std::memcmp(locked_client_mac, mac, 6) != 0;
  portEXIT_CRITICAL(&locked_client_lock);
  return reject;
}

/*
 * 客户端信号强度根据 RSSI 分级着色：
 *   >= -60 dBm 绿色、>= -78 dBm 橙色、其余红色。
 * 界面按需求直接显示数值和 dB；已锁定但当前未连接的客户端没有实时 RSSI，
 * 显示 "-- dB" 避免把 0 误判为强信号。
 */
void UpdateClientSignalLabel(lv_obj_t* label, bool connected, int rssi)
{
  if (label == nullptr)
  {
    return;
  }
  if (!connected)
  {
    lv_label_set_text(label, "-- dB");
    lv_obj_set_style_text_color(label, lv_color_hex(kSubtext), 0);
    return;
  }

  char text[16];
  std::snprintf(text, sizeof(text), "%d dB", rssi);
  lv_label_set_text(label, text);
  const uint32_t color = rssi >= -60 ? kMint : (rssi >= -78 ? kOrange : kRed);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
}

void LockStorageTask(void*)
{
  LockStorageRequest request = {};
  while (xQueueReceive(lock_storage_queue, &request, portMAX_DELAY) == pdTRUE)
  {
    nvs_handle_t handle = 0;
    if (nvs_open(kLockNvsNamespace, NVS_READWRITE, &handle) != ESP_OK)
    {
      continue;
    }
    if (request.valid)
    {
      (void)nvs_set_blob(handle, kLockedMacKey, request.mac, sizeof(request.mac));
    }
    else
    {
      (void)nvs_erase_key(handle, kLockedMacKey);
    }
    (void)nvs_commit(handle);
    nvs_close(handle);
  }
  vTaskDelete(nullptr);
}

void QueueLockStorage(const uint8_t* mac, bool valid)
{
  if (lock_storage_queue == nullptr)
  {
    return;
  }
  LockStorageRequest request = {};
  request.valid = valid;
  if (valid)
  {
    std::memcpy(request.mac, mac, sizeof(request.mac));
  }
  (void)xQueueSend(lock_storage_queue, &request, pdMS_TO_TICKS(50));
}

bool ClientIsLocked(const uint8_t mac[6])
{
  portENTER_CRITICAL(&locked_client_lock);
  const bool locked =
      locked_client_valid && std::memcmp(locked_client_mac, mac, 6) == 0;
  portEXIT_CRITICAL(&locked_client_lock);
  return locked;
}

void LockClient(const uint8_t mac[6])
{
  portENTER_CRITICAL(&locked_client_lock);
  std::memcpy(locked_client_mac, mac, 6);
  locked_client_valid = true;
  portEXIT_CRITICAL(&locked_client_lock);
  QueueLockStorage(mac, true);
}

void UnlockClient()
{
  portENTER_CRITICAL(&locked_client_lock);
  locked_client_valid = false;
  std::memset(locked_client_mac, 0, sizeof(locked_client_mac));
  portEXIT_CRITICAL(&locked_client_lock);
  QueueLockStorage(nullptr, false);
}

void LoadLockedClient()
{
  nvs_handle_t handle = 0;
  if (nvs_open(kLockNvsNamespace, NVS_READONLY, &handle) != ESP_OK)
  {
    return;
  }
  uint8_t mac[6] = {};
  size_t size = sizeof(mac);
  const esp_err_t result = nvs_get_blob(handle, kLockedMacKey, mac, &size);
  nvs_close(handle);
  if (result != ESP_OK || size != sizeof(mac))
  {
    return;
  }
  portENTER_CRITICAL(&locked_client_lock);
  std::memcpy(locked_client_mac, mac, sizeof(mac));
  locked_client_valid = true;
  portEXIT_CRITICAL(&locked_client_lock);
}

bool CopyLockedClient(uint8_t output[6])
{
  portENTER_CRITICAL(&locked_client_lock);
  const bool valid = locked_client_valid;
  if (valid)
  {
    std::memcpy(output, locked_client_mac, 6);
  }
  portEXIT_CRITICAL(&locked_client_lock);
  return valid;
}

void OnClientConnected(void*,
                       esp_event_base_t event_base,
                       int32_t event_id,
                       void* event_data)
{
  if (event_base != WIFI_EVENT ||
      event_id != WIFI_EVENT_AP_STACONNECTED ||
      event_data == nullptr)
  {
    return;
  }
  const auto* event =
      static_cast<const wifi_event_ap_staconnected_t*>(event_data);
  if (ClientShouldBeRejected(event->mac))
  {
    (void)esp_wifi_deauth_sta(event->aid);
  }
}

void RejectUnlockedClients()
{
  wifi_sta_list_t clients{};
  if (esp_wifi_ap_get_sta_list(&clients) != ESP_OK)
  {
    return;
  }
  for (uint8_t index = 0; index < clients.num; ++index)
  {
    if (!ClientShouldBeRejected(clients.sta[index].mac))
    {
      continue;
    }
    uint16_t aid = 0;
    if (esp_wifi_ap_get_sta_aid(clients.sta[index].mac, &aid) == ESP_OK)
    {
      (void)esp_wifi_deauth_sta(aid);
    }
  }
}

adc_oneshot_unit_handle_t voltage_adc_ = nullptr;
adc_cali_handle_t voltage_cali_ = nullptr;
bool voltage_adc_ready_ = false;

lv_obj_t* AddBox(lv_obj_t* parent, int x, int y, int width, int height,
                 uint32_t color, int radius = 0)
{
  lv_obj_t* object = lv_obj_create(parent);
  lv_obj_set_pos(object, x, y);
  lv_obj_set_size(object, width, height);
  lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(object, 0, 0);
  lv_obj_set_style_outline_width(object, 0, 0);
  lv_obj_set_style_shadow_width(object, 0, 0);
  lv_obj_set_style_radius(object, radius, 0);
  lv_obj_set_style_pad_all(object, 0, 0);
  lv_obj_set_scrollbar_mode(object, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_scrollable(object, false);
  lv_obj_set_clickable(object, false);
  return object;
}

lv_obj_t* AddPage()
{
  lv_obj_t* page = AddBox(nullptr, 0, 0, kDisplayWidth, kDisplayHeight,
                          kBackground);
  lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);
  return page;
}

lv_obj_t* AddImage(lv_obj_t* parent, const lv_image_dsc_t& source, int x, int y,
                   int width = 0, int height = 0)
{
  lv_obj_t* image = lv_image_create(parent);
  lv_image_set_src(image, &source);
  lv_obj_set_pos(image, x, y);
  if (width > 0 && height > 0)
  {
    lv_obj_set_size(image, width, height);
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_STRETCH);
    lv_image_set_antialias(image, true);
  }
  lv_obj_set_clickable(image, false);
  return image;
}

int32_t BaselineToTop(const lv_font_t* font, int baseline)
{
  return baseline - (font->line_height - font->base_line);
}

lv_obj_t* AddText(lv_obj_t* parent, int x, int baseline, int width,
                  const char* text, uint32_t color, const lv_font_t* font,
                  lv_text_align_t align = LV_TEXT_ALIGN_LEFT,
                  int letter_space = 0)
{
  lv_obj_t* label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
  lv_obj_set_pos(label, x, BaselineToTop(font, baseline));
  if (width > 0)
  {
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, align, 0);
  }
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_letter_space(label, letter_space, 0);
  lv_obj_set_style_pad_all(label, 0, 0);
  return label;
}

lv_obj_t* AddBackHeader(lv_obj_t* page, const char* title, const lv_font_t* font)
{
  AddBox(page, 8, 7, 39, 34, kTile, 11);
  AddImage(page, UiAssets::kLeft, 16, 12);
  return AddText(page, 58, 31, 0, title, kForeground, font);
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
  if (adc_cali_create_scheme_curve_fitting(&calibration_config,
                                           &voltage_cali_) != ESP_OK)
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
  LoadLockedClient();
  lock_storage_queue = xQueueCreate(4, sizeof(LockStorageRequest));
  if (lock_storage_queue != nullptr)
  {
    (void)xTaskCreate(LockStorageTask, "lock_nvs", kLockStorageStack, nullptr, 3,
                      nullptr);
  }
  RejectUnlockedClients();
  started_ = true;
  core_ = core;
  (void)esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED,
                                   &OnClientConnected, nullptr);
  return xTaskCreatePinnedToCoreWithCaps(
             &UiDashboard::TaskEntry, "ui", kStackSize, this, kPriority, nullptr, core,
             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void UiDashboard::TaskEntry(void* arg)
{
  static_cast<UiDashboard*>(arg)->Run();
}

void UiDashboard::Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels)
{
  auto* self = static_cast<UiDashboard*>(lv_display_get_user_data(display));
  const bool last_part = lv_display_flush_is_last(display);
  const bool first_boot_frame =
      self->boot_screen_ != nullptr && !self->display_on_ && last_part;
  const bool full_boot_frame =
      self->boot_screen_ != nullptr && self->boot_progress_width_ >= kBootTrackWidth &&
      last_part;
  const auto done_cb = full_boot_frame ? &UiDashboard::BootFullFlushDone
                                       : (first_boot_frame ? &UiDashboard::BootFlushDone
                                                           : &UiDashboard::FlushDone);
  if (!self->display_.DrawBitmapAsync(area->x1, area->y1, area->x2 + 1, area->y2 + 1,
                                      pixels, done_cb, display))
  {
    lv_display_flush_ready(display);
  }
}

void UiDashboard::FlushDone(void* ctx)
{
  lv_display_flush_ready(static_cast<lv_display_t*>(ctx));
}

void UiDashboard::BootFlushDone(void* ctx)
{
  auto* display = static_cast<lv_display_t*>(ctx);
  auto* self = static_cast<UiDashboard*>(lv_display_get_user_data(display));
  lv_display_flush_ready(display);
  self->boot_first_frame_done_.store(true, std::memory_order_release);
}

void UiDashboard::BootFullFlushDone(void* ctx)
{
  auto* display = static_cast<lv_display_t*>(ctx);
  auto* self = static_cast<UiDashboard*>(lv_display_get_user_data(display));
  lv_display_flush_ready(display);
  self->boot_full_frame_done_.store(true, std::memory_order_release);
}

void UiDashboard::BuildUi()
{
  boot_screen_ = AddPage();
  lv_obj_set_style_bg_color(boot_screen_, lv_color_hex(0x000000), 0);
  AddText(boot_screen_, 0, 74, kDisplayWidth, "HZ-DAP", kForeground, &hz_font_sg_38,
          LV_TEXT_ALIGN_CENTER, 0);
  AddBox(boot_screen_, kBootTrackX, kBootTrackY, kBootTrackWidth, 2, kLine, 1);
  boot_progress_fill_ = AddBox(boot_screen_, kBootTrackX, kBootTrackY, 0, 2,
                               kForeground, 1);
  boot_progress_dot_ =
      AddBox(boot_screen_, kBootTrackX - kBootDotSize / 2,
             kBootTrackY + 1 - kBootDotSize / 2, kBootDotSize, kBootDotSize,
             kForeground, kBootDotSize / 2);
  lv_obj_set_hidden(boot_progress_fill_, true);

  BuildHomePage();
  BuildDeviceInfoPage();
  BuildNetworkPage();
  BuildPasswordPage();
  BuildClientsPage();
  BuildClientConfirmPage();
  BuildInterfacesPage();
  BuildPortPage();
  BuildMemoryPage();
  BuildFlashPage();
}

void UiDashboard::BuildHomePage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kHome)] = page;

  AddImage(page, UiAssets::kHero, 179, 4);
  AddText(page, 15, 51, 0, "HZ-DAP", kForeground, &hz_font_sg_38,
          LV_TEXT_ALIGN_LEFT, -1);
  AddImage(page, UiAssets::kWifi, 15, 64, 22, 22);
  clients_label_ =
      AddText(page, 42, 83, 0, "0 台", kForeground, &hz_font_cjk_17);
  AddBox(page, 83, 68, 2, 17, kLine, 1);
  AddImage(page, UiAssets::kBolt, 91, 66);
  voltage_label_ =
      AddText(page, 114, 83, 0, "-- V", kForeground, &hz_font_sg_17);

  constexpr int kCardX[3] = {8, 112, 216};
  constexpr int kIconX[3] = {42, 146, 250};
  constexpr const char* kLabels[3] = {"网络", "接口", "内存"};
  constexpr const lv_image_dsc_t* kIcons[3] = {
      &UiAssets::kWifi,
      &UiAssets::kPorts,
      &UiAssets::kChip,
  };
  for (int index = 0; index < 3; ++index)
  {
    AddBox(page, kCardX[index], 104, 96, 62, kTile, 13);
    AddImage(page, *kIcons[index], kIconX[index], 109);
    AddText(page, kCardX[index], 157, 96, kLabels[index], kForeground,
            &hz_font_cjk_17, LV_TEXT_ALIGN_CENTER, 1);
  }
}

/*
 * 设备信息页。
 *
 * 当前只展示编译期确定的 DAP 型号，不加入版本、MAC 或端口等尚未要求的字段。
 * 左侧复用主页同款绿色芯片图，右侧使用完整 ASCII 字体显示 Config::kDeviceModelName，
 * 既避免新增字体资源，也保证 "X1 Pro" 与 "N1" 两套代码切换时不会缺字。
 */
void UiDashboard::BuildDeviceInfoPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kDeviceInfo)] = page;
  AddBackHeader(page, "设备", &hz_font_cjk_20);
  AddImage(page, UiAssets::kChip, 277, 11);

  /* 单张信息卡与网络/内存页保持相同边距、圆角和底色，不增加多余数据项。 */
  AddBox(page, 9, 49, 302, 113, kTile, 13);
  AddImage(page, UiAssets::kHero, 24, 72, 88, 64);
  AddText(page, 126, 123, 170, Config::kDeviceModelName, kMint,
          &hz_font_sg_24, LV_TEXT_ALIGN_CENTER, 1);
}

void UiDashboard::BuildNetworkPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kNetwork)] = page;
  AddBackHeader(page, "网络", &hz_font_cjk_20);

  AddImage(page, UiAssets::kTerm, 199, 13);
  AddText(page, 210, 30, 95, "TCP 3334", kSubtext, &hz_font_sg_17,
          LV_TEXT_ALIGN_RIGHT);
  AddText(page, 15, 93, 0, "192.168.4.1", kForeground, &hz_font_sg_42);
  AddImage(page, UiAssets::kWifi, 255, 55, 45, 45);

  AddBox(page, 9, 112, 147, 52, kTile, 13);
  AddText(page, 20, 145, 108, ProbeAccessPointSsid(), kForeground,
          &hz_font_sg_20);
  AddImage(page, UiAssets::kRight, 130, 128);

  AddBox(page, 164, 112, 147, 52, kTile, 13);
  network_clients_label_ =
      AddText(page, 176, 145, 108, "客户端 0", kForeground,
              &hz_font_cjk_20);
  AddImage(page, UiAssets::kRight, 286, 128);
}

void UiDashboard::BuildPasswordPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kPassword)] = page;
  AddBackHeader(page, "热点密码", &hz_font_cjk_20);
  AddImage(page, UiAssets::kWifi, 279, 12, 25, 25);

  AddText(page, 17, 86, 0, ProbeAccessPointSsid(), kSubtext, &hz_font_sg_24);
  AddBox(page, 9, 103, 302, 61, kTile, 13);
  for (size_t index = 0; index < kPasswordLength; ++index)
  {
    password_dots_[index] =
        AddBox(page, 26 + static_cast<int>(index) * 23, 129, 10, 10,
               kForeground, LV_RADIUS_CIRCLE);
  }
  password_value_label_ =
      AddText(page, 24, 145, 220, Config::kSoftApPassword, kForeground,
              &hz_font_sg_32);
  lv_obj_set_hidden(password_value_label_, true);

  eye_icon_ = AddImage(page, UiAssets::kEye, 264, 120);
  eye_off_icon_ = AddImage(page, UiAssets::kHide, 264, 120);
  lv_obj_set_hidden(eye_off_icon_, true);
}

void UiDashboard::BuildClientsPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kClients)] = page;
  clients_title_label_ =
      AddBackHeader(page, "客户端", &hz_font_cjk_20);
  clients_count_label_ =
      AddText(page, 178, 31, 124, "未锁定", kSubtext, &hz_font_cjk_20,
              LV_TEXT_ALIGN_RIGHT);

  clients_empty_label_ =
      AddText(page, 9, 92, 302, "暂无客户端", kSubtext, &hz_font_cjk_20,
              LV_TEXT_ALIGN_CENTER);

  for (size_t index = 0; index < kClientCount; ++index)
  {
    const int y = 45 + static_cast<int>(index) * 30;
    client_row_boxes_[index] = AddBox(page, 9, y, 302, 30, kTile, 9);
    /*
     * 身份码改为左对齐并左移，给后面的 RSSI 留出独立列：
     *   x=16..119  四码 AB:CD
     *   x=126..207 信号强度 -55 dBm
     *   x=214..301 锁定/解锁按钮，位置保持不变
     */
    client_mac_labels_[index] =
        AddText(page, 16, y + 24, 104, "", kForeground, &hz_font_sg_32,
                LV_TEXT_ALIGN_LEFT, 1);
    client_signal_labels_[index] =
        AddText(page, 126, y + 23, 82, "-- dB", kSubtext, &hz_font_sg_17,
                LV_TEXT_ALIGN_LEFT);
    client_action_boxes_[index] =
        AddBox(page, 214, y, 88, 30, kLine, 9);
    client_action_labels_[index] =
        AddText(page, 214, y + 22, 88, "锁定", kRed, &hz_font_cjk_20,
                LV_TEXT_ALIGN_CENTER);
    lv_obj_set_hidden(client_row_boxes_[index], true);
    lv_obj_set_hidden(client_mac_labels_[index], true);
    lv_obj_set_hidden(client_signal_labels_[index], true);
    lv_obj_set_hidden(client_action_boxes_[index], true);
    lv_obj_set_hidden(client_action_labels_[index], true);
  }
}

void UiDashboard::BuildClientConfirmPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kClientConfirm)] = page;
  AddBackHeader(page, "锁定客户端", &hz_font_cjk_20);

  client_confirm_mac_label_ =
      AddText(page, 17, 82, 286, "MAC --:--:--", kForeground,
              &hz_font_sg_20);
  AddText(page, 17, 112, 286, "只允许该设备连接", kOrange,
          &hz_font_cjk_20);

  AddBox(page, 20, 125, 128, 37, kTile, 10);
  AddText(page, 20, 150, 128, "取消", kForeground, &hz_font_cjk_20,
          LV_TEXT_ALIGN_CENTER);
  AddBox(page, 172, 125, 128, 37, kTile, 10);
  AddText(page, 172, 150, 128, "锁定", kRed, &hz_font_cjk_20,
          LV_TEXT_ALIGN_CENTER);
}

void UiDashboard::BuildInterfacesPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kInterfaces)] = page;
  AddBackHeader(page, "接口", &hz_font_cjk_20);
  AddText(page, 230, 31, 73, "TCP", kBlue, &hz_font_sg_18,
          LV_TEXT_ALIGN_RIGHT);

  for (uint8_t index = 0; index < kPortCount; ++index)
  {
    const bool wide = (kPortCount % 2U != 0U) && index + 1U == kPortCount;
    const int x = wide ? 9 : 9 + static_cast<int>(index % 2U) * 154;
    const int y = 49 + static_cast<int>(index / 2U) * 59;
    const int width = wide ? 302 : 148;
    AddBox(page, x, y, width, 54, kTile, 11);
    AddText(page, x + 12, y + 20, width - 36, kPortTitles[index], kSubtext,
            &hz_font_inter_15);
    AddText(page, x + 12, y + 46, width - 38, kPortValues[index], kForeground,
            &hz_font_sg_24);
    AddImage(page, UiAssets::kRight, x + width - 28, y + 18);
  }
}

void UiDashboard::BuildPortPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kPort)] = page;
  port_title_label_ = AddBackHeader(page, kPortTitles[0], &hz_font_inter_20);
  AddImage(page, UiAssets::kPorts, 277, 11);
  port_value_label_ =
      AddText(page, 0, 114, kDisplayWidth, kPortValues[0], kForeground,
              &hz_font_sg_66, LV_TEXT_ALIGN_CENTER);
  AddText(page, 125, 150, 0, "TCP", kBlue, &hz_font_sg_18);
  AddText(page, 163, 150, 0, "端口", kBlue, &hz_font_cjk_17);
}

void UiDashboard::BuildMemoryPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kMemory)] = page;
  AddBackHeader(page, "内存", &hz_font_cjk_20);

  AddImage(page, UiAssets::kChip, 16, 50);
  AddText(page, 51, 74, 0, "内部 RAM", kSubtext, &hz_font_cjk_17);
  heap_label_ = AddText(page, 170, 77, 90, "0", kForeground, &hz_font_sg_28,
                        LV_TEXT_ALIGN_RIGHT);
  AddText(page, 268, 77, 0, "KB", kForeground, &hz_font_sg_18);
  AddBox(page, 17, 88, 286, 1, kLine);

  AddImage(page, UiAssets::kRam, 16, 91);
  AddText(page, 51, 118, 0, "PSRAM", kSubtext, &hz_font_inter_17);
  psram_label_ = AddText(page, 170, 118, 90, "0", kForeground,
                         &hz_font_sg_28, LV_TEXT_ALIGN_RIGHT);
  AddText(page, 268, 118, 0, "MB", kForeground, &hz_font_sg_18);
  AddBox(page, 17, 129, 286, 1, kLine);

  AddImage(page, UiAssets::kDisk, 16, 132);
  AddText(page, 51, 159, 0, "Flash", kSubtext, &hz_font_inter_17);
  flash_label_ = AddText(page, 170, 159, 90, "0", kForeground,
                         &hz_font_sg_28, LV_TEXT_ALIGN_RIGHT);
  AddText(page, 268, 159, 0, "MB", kForeground, &hz_font_sg_18);
}

void UiDashboard::BuildFlashPage()
{
  lv_obj_t* page = AddPage();
  pages_[static_cast<size_t>(Page::kFlash)] = page;

  AddText(page, 17, 32, 0, "N32 烧录", kForeground, &hz_font_cjk_20);
  flash_mode_label_ =
      AddText(page, 256, 30, 48, "SWD", kSubtext, &hz_font_sg_18,
              LV_TEXT_ALIGN_RIGHT);
  flash_mode_dot_ = AddBox(page, 252, 20, 8, 8, kOrange, LV_RADIUS_CIRCLE);

  flash_arc_ = lv_arc_create(page);
  lv_obj_set_pos(flash_arc_, 14, 48);
  lv_obj_set_size(flash_arc_, 118, 118);
  lv_obj_remove_style(flash_arc_, nullptr, LV_PART_KNOB);
  lv_obj_set_style_bg_opa(flash_arc_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(flash_arc_, 0, 0);
  lv_obj_set_style_pad_all(flash_arc_, 0, 0);
  lv_obj_set_style_arc_width(flash_arc_, 10, LV_PART_MAIN);
  lv_obj_set_style_arc_width(flash_arc_, 10, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(flash_arc_, lv_color_hex(kLine), LV_PART_MAIN);
  lv_obj_set_style_arc_color(flash_arc_, lv_color_hex(kOrange),
                             LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(flash_arc_, true, LV_PART_MAIN);
  lv_obj_set_style_arc_rounded(flash_arc_, true, LV_PART_INDICATOR);
  lv_arc_set_rotation(flash_arc_, 270);
  lv_arc_set_bg_angles(flash_arc_, 0, 360);
  lv_arc_set_range(flash_arc_, 0, 100);
  lv_arc_set_value(flash_arc_, 0);
  lv_obj_set_clickable(flash_arc_, false);
  flash_indicator_color_ = kOrange;

  flash_percent_label_ =
      AddText(page, 14, 117, 118, "0%", kForeground, &hz_font_sg_30,
              LV_TEXT_ALIGN_CENTER);
  flash_check_ = AddImage(page, UiAssets::kOk, 49, 83);
  lv_obj_set_hidden(flash_check_, true);

  /*
   * 参考旧版 USB OTA 的两阶段界面：下载阶段显示 STEP 1/2，N32 重启并搬运新固件
   * 时显示 STEP 2/2。Inter 15 字体已包含大写字母、数字和斜杠，不需要增加字库。
   */
  flash_step_label_ =
      AddText(page, 151, 62, 0, "STEP 1/2", kSubtext, &hz_font_inter_15);
  flash_status_label_ =
      AddText(page, 151, 85, 0, "正在烧录", kOrange, &hz_font_cjk_20);
  flash_bytes_label_ =
      AddText(page, 151, 119, 0, "0.0 KiB", kForeground, &hz_font_sg_24);
  flash_total_label_ =
      AddText(page, 151, 147, 0, "共 0.0 KiB", kSubtext, &hz_font_cjk_17);

  /*
   * 完成/失败页不再自动关闭，显示一个明确的“返回”确认区域。它只在任务结束后
   * 出现，并替换原本的阶段说明；用户单击后才回主页，避免结果页一闪而过。
   */
  flash_return_box_ = AddBox(page, 151, 132, 164, 30, kLine, 9);
  flash_return_label_ =
      AddText(page, 151, 155, 164, "返回", kForeground, &hz_font_cjk_20,
              LV_TEXT_ALIGN_CENTER);
  lv_obj_set_hidden(flash_return_box_, true);
  lv_obj_set_hidden(flash_return_label_, true);
}

void UiDashboard::ShowPage(Page page)
{
  if (page_ == Page::kPassword && page != Page::kPassword)
  {
    SetPasswordVisible(false);
  }
  if (page == Page::kPassword)
  {
    SetPasswordVisible(false);
  }
  page_ = page;
  lv_obj_t* screen = pages_[static_cast<size_t>(page)];
  lv_screen_load_anim(screen, LV_SCREEN_LOAD_ANIM_FADE_IN,
                      kPageTransitionMs, 0, false);
  SetScreenAnimationEaseOut(screen);
}

void UiDashboard::ShowPort(uint8_t index)
{
  index = static_cast<uint8_t>(std::min<size_t>(index, kPortCount - 1U));
  port_index_ = index;
  if (port_title_label_ != nullptr)
  {
    lv_label_set_text(port_title_label_, kPortTitles[index]);
  }
  if (port_value_label_ != nullptr)
  {
    lv_label_set_text(port_value_label_, kPortValues[index]);
  }
  ShowPage(Page::kPort);
}

void UiDashboard::NavigateMain(int delta)
{
  int index = static_cast<int>(PageToIndex(page_));
  index = (index + delta + 4) % 4;
  ShowPage(IndexToPage(static_cast<uint8_t>(index)));
}

void UiDashboard::ReturnFromSubpage()
{
  if (page_ == Page::kFlash)
  {
    return;
  }
  ShowPage(ParentPage(page_));
}

void UiDashboard::SetPasswordVisible(bool visible)
{
  password_visible_ = visible;
  if (password_value_label_ == nullptr)
  {
    return;
  }
  if (visible)
  {
    lv_obj_set_hidden(password_value_label_, false);
    for (lv_obj_t* dot : password_dots_)
    {
      lv_obj_set_hidden(dot, true);
    }
    lv_obj_set_hidden(eye_icon_, true);
    lv_obj_set_hidden(eye_off_icon_, false);
    password_hide_at_ms_ = TickMs() + kPasswordRevealMs;
  }
  else
  {
    lv_obj_set_hidden(password_value_label_, true);
    for (lv_obj_t* dot : password_dots_)
    {
      lv_obj_set_hidden(dot, false);
    }
    lv_obj_set_hidden(eye_icon_, false);
    lv_obj_set_hidden(eye_off_icon_, true);
    password_hide_at_ms_ = 0;
  }
}

void UiDashboard::HandleTouch(const TouchEvent& event)
{
  if (boot_screen_ != nullptr)
  {
    return;
  }
  /*
   * 烧录/搬运页在任务运行中不接受触摸；完成后页面持续显示，只允许用户单击
   * “返回”确认区回主页。这里不把单击解释成自动跳转，避免误触丢失结果。
   */
  if (page_ == Page::kFlash)
  {
    const N32UpdateSnapshot status = N32UpdateStatus::Get();
    if (!status.active && status.has_status &&
        (event.gesture == TouchGesture::kTap ||
         event.gesture == TouchGesture::kDoubleTap))
    {
      HandleTap(event.x, event.y);
    }
    return;
  }
  if (password_visible_ && static_cast<int32_t>(TickMs() - password_hide_at_ms_) >= 0)
  {
    SetPasswordVisible(false);
  }

  if (event.gesture == TouchGesture::kSwipeLeft ||
      event.gesture == TouchGesture::kSwipeRight)
  {
    if (page_ == Page::kHome || page_ == Page::kNetwork ||
        page_ == Page::kInterfaces || page_ == Page::kMemory)
    {
      NavigateMain(event.gesture == TouchGesture::kSwipeLeft ? 1 : -1);
    }
    else
    {
      ReturnFromSubpage();
    }
    return;
  }
  if (event.gesture == TouchGesture::kTap ||
      event.gesture == TouchGesture::kDoubleTap)
  {
    HandleTap(event.x, event.y);
  }
}

void UiDashboard::HandleTap(uint16_t x, uint16_t y)
{
  switch (page_)
  {
    case Page::kHome:
      /*
       * 右上角绿色 kHero 的图片位置为 (179, 4)，原始尺寸 136x98。点击区域与图片
       * 实际覆盖范围一致，且下边界在三个 102 px 起点的功能卡片之前，不会抢卡片点击。
       */
      if (InRect(x, y, 179, 4, 136, 98))
      {
        ShowPage(Page::kDeviceInfo);
      }
      else if (InRect(x, y, 8, 102, 96, 67))
      {
        ShowPage(Page::kNetwork);
      }
      else if (InRect(x, y, 112, 102, 96, 67))
      {
        ShowPage(Page::kInterfaces);
      }
      else if (InRect(x, y, 216, 102, 96, 67))
      {
        ShowPage(Page::kMemory);
      }
      break;

    case Page::kDeviceInfo:
      /* 与所有二级页面一致：点击左上角返回按钮回到主页。 */
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kHome);
      }
      break;

    case Page::kNetwork:
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kHome);
      }
      else if (InRect(x, y, 9, 112, 147, 52))
      {
        ShowPage(Page::kPassword);
      }
      else if (InRect(x, y, 164, 112, 147, 52))
      {
        clients_show_locked_ = false;
        ShowPage(Page::kClients);
      }
      break;

    case Page::kPassword:
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kNetwork);
      }
      else if (InRect(x, y, 9, 103, 302, 61))
      {
        SetPasswordVisible(!password_visible_);
      }
      break;

    case Page::kInterfaces:
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kHome);
        break;
      }
      for (uint8_t index = 0; index < kPortCount; ++index)
      {
        const bool wide = (kPortCount % 2U != 0U) && index + 1U == kPortCount;
        const int left = wide ? 9 : 9 + static_cast<int>(index % 2U) * 154;
        const int top = 49 + static_cast<int>(index / 2U) * 59;
        const int width = wide ? 302 : 148;
        if (InRect(x, y, left, top, width, 54))
        {
          ShowPort(index);
          break;
        }
      }
      break;

    case Page::kPort:
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kInterfaces);
      }
      break;

    case Page::kMemory:
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kHome);
      }
      break;

    case Page::kClients:
      if (InRect(x, y, 0, 0, 52, 48))
      {
        ShowPage(Page::kNetwork);
        break;
      }
      if (InRect(x, y, 166, 0, 146, 48))
      {
        clients_show_locked_ = !clients_show_locked_;
        UpdateData();
        break;
      }
      for (size_t index = 0; index < kClientCount; ++index)
      {
        if (clients_show_locked_)
        {
          const int row_top = 45 + static_cast<int>(index) * 30;
          if (InRect(x, y, 9, row_top, 302, 30))
          {
            UnlockClient();
            clients_show_locked_ = false;
            UpdateData();
            break;
          }
          continue;
        }
        const int top = 45 + static_cast<int>(index) * 30;
        if (!InRect(x, y, 214, top, 88, 30))
        {
          continue;
        }
        if (index >= active_client_count_)
        {
          break;
        }
        if (ClientIsLocked(active_client_macs_[index]))
        {
          UnlockClient();
          clients_show_locked_ = false;
          UpdateData();
          break;
        }
        std::memcpy(client_confirm_mac_, active_client_macs_[index], 6);
        client_confirm_valid_ = true;
        char text[48];
        std::snprintf(text, sizeof(text), "MAC %02X:%02X:%02X:%02X:%02X:%02X",
                      client_confirm_mac_[0], client_confirm_mac_[1],
                      client_confirm_mac_[2], client_confirm_mac_[3],
                      client_confirm_mac_[4], client_confirm_mac_[5]);
        lv_label_set_text(client_confirm_mac_label_, text);
        ShowPage(Page::kClientConfirm);
        break;
      }
      break;

    case Page::kClientConfirm:
      if (InRect(x, y, 0, 0, 52, 48) ||
          InRect(x, y, 20, 125, 128, 37))
      {
        clients_show_locked_ = false;
        ShowPage(Page::kClients);
        break;
      }
      if (InRect(x, y, 172, 125, 128, 37) && client_confirm_valid_)
      {
        LockClient(client_confirm_mac_);
        RejectUnlockedClients();
        client_confirm_valid_ = false;
        clients_show_locked_ = true;
        UpdateData();
        ShowPage(Page::kClients);
      }
      break;

    case Page::kFlash: {
      const N32UpdateSnapshot status = N32UpdateStatus::Get();
      if (!status.active && status.has_status &&
          InRect(x, y, 151, 132, 164, 30))
      {
        ShowPage(Page::kHome);
      }
      break;
    }
    case Page::kCount:
      break;
  }
}

void UiDashboard::UpdateData()
{
  if (clients_label_ == nullptr)
  {
    return;
  }

  char text[32];
  wifi_sta_list_t clients{};
  if (esp_wifi_ap_get_sta_list(&clients) != ESP_OK)
  {
    clients.num = 0;
  }
  const size_t client_count =
      std::min<size_t>(clients.num, kClientCount);
  active_client_count_ = client_count;
  for (size_t index = 0; index < client_count; ++index)
  {
    std::memcpy(active_client_macs_[index], clients.sta[index].mac, 6);
  }
  std::snprintf(text, sizeof(text), "%u 台", static_cast<unsigned>(client_count));
  lv_label_set_text(clients_label_, text);
  if (network_clients_label_ != nullptr)
  {
    std::snprintf(text, sizeof(text), "客户端 %u",
                  static_cast<unsigned>(client_count));
    lv_label_set_text(network_clients_label_, text);
  }
  uint8_t locked_mac[6] = {};
  const bool locked_valid = CopyLockedClient(locked_mac);
  const size_t visible_count =
      clients_show_locked_ ? (locked_valid ? 1U : 0U) : client_count;

  if (clients_title_label_ != nullptr)
  {
    if (clients_show_locked_)
    {
      lv_label_set_text(clients_title_label_, "已锁定");
    }
    else
    {
      std::snprintf(text, sizeof(text), "客户端 %u",
                    static_cast<unsigned>(client_count));
      lv_label_set_text(clients_title_label_, text);
    }
  }
  if (clients_count_label_ != nullptr)
  {
    if (clients_show_locked_)
    {
      lv_label_set_text(clients_count_label_, "返回");
    }
    else
    {
      lv_label_set_text(clients_count_label_,
                        locked_valid ? "已锁定" : "未锁定");
    }
  }
  if (clients_empty_label_ != nullptr)
  {
    lv_label_set_text(clients_empty_label_,
                      clients_show_locked_ ? "未锁定" : "暂无客户端");
    lv_obj_set_hidden(clients_empty_label_, visible_count != 0U);
  }
  for (size_t index = 0; index < kClientCount; ++index)
  {
    const bool visible = index < visible_count;
    lv_obj_set_hidden(client_row_boxes_[index], !visible);
    lv_obj_set_hidden(client_mac_labels_[index], !visible);
    lv_obj_set_hidden(client_signal_labels_[index], !visible);
    lv_obj_set_hidden(client_action_boxes_[index], !visible);
    lv_obj_set_hidden(client_action_labels_[index], !visible);
    if (!visible)
    {
      continue;
    }

    if (clients_show_locked_)
    {
      std::snprintf(text, sizeof(text), "%02X:%02X",
                    locked_mac[4], locked_mac[5]);
      lv_label_set_text(client_mac_labels_[index], text);
      /*
       * 锁定页只显示一条已保存记录。若该设备当前仍在线，则从 AP 客户端列表中
       * 找到匹配 MAC 读取实时 RSSI；不在线时显示 "-- dBm"。
       */
      bool connected = false;
      int rssi = 0;
      for (size_t active = 0; active < client_count; ++active)
      {
        if (std::memcmp(clients.sta[active].mac, locked_mac, 6) == 0)
        {
          connected = true;
          rssi = clients.sta[active].rssi;
          break;
        }
      }
      UpdateClientSignalLabel(client_signal_labels_[index], connected, rssi);
      lv_label_set_text(client_action_labels_[index], "解锁");
      lv_obj_set_style_text_color(client_action_labels_[index],
                                  lv_color_hex(kMint), 0);
    }
    else
    {
      const uint8_t* mac = clients.sta[index].mac;
      std::snprintf(text, sizeof(text), "%02X:%02X", mac[4], mac[5]);
      lv_label_set_text(client_mac_labels_[index], text);
      UpdateClientSignalLabel(client_signal_labels_[index], true,
                              clients.sta[index].rssi);

      if (ClientIsLocked(mac))
      {
        lv_label_set_text(client_action_labels_[index], "解锁");
        lv_obj_set_style_text_color(client_action_labels_[index],
                                    lv_color_hex(kMint), 0);
      }
      else
      {
        lv_label_set_text(client_action_labels_[index], "锁定");
        lv_obj_set_style_text_color(client_action_labels_[index],
                                    lv_color_hex(kRed), 0);
      }
    }
  }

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

  const unsigned heap_free = static_cast<unsigned>(
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  std::snprintf(text, sizeof(text), "%u", heap_free / 1024U);
  lv_label_set_text(heap_label_, text);

  const unsigned psram_free = static_cast<unsigned>(
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  std::snprintf(text, sizeof(text), "%.1f", psram_free / (1024.0 * 1024.0));
  lv_label_set_text(psram_label_, text);

  const uint32_t flash_bytes = kPhysicalFlashBytes - kPartitionsEnd;
  std::snprintf(text, sizeof(text), "%.1f", flash_bytes / (1024.0 * 1024.0));
  lv_label_set_text(flash_label_, text);
}

void UiDashboard::UpdateFirmwarePage()
{
  N32UpdateStatus::Tick();
  const N32UpdateSnapshot status = N32UpdateStatus::Get();
  if (!status.has_status)
  {
    return;
  }

  if (status.generation != update_generation_)
  {
    update_generation_ = status.generation;
    ShowPage(Page::kFlash);
  }

  const bool complete = !status.active && status.success;
  const bool failed = !status.active && !status.success;
  const uint32_t color = failed ? kRed : (complete ? kMint : kOrange);
  if (color != flash_indicator_color_)
  {
    flash_indicator_color_ = color;
    lv_obj_set_style_arc_color(flash_arc_, lv_color_hex(color),
                               LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(flash_mode_dot_, lv_color_hex(color), 0);
  }

  lv_label_set_text(flash_mode_label_, status.mode == UpdateMode::kUsbOta ? "OTA"
                                                                           : "SWD");
  /*
   * OTA 的两段与旧版保持一致：
   *   - preparing/erasing/programming：STEP 1/2，下载固件到 N32；
   *   - installing/verifying/rebooting：STEP 2/2，N32 校验并搬运/安装；
   *   - 完成或失败后显示结果，不再保留“下载中”的阶段标记。
   */
  if (status.mode == UpdateMode::kUsbOta)
  {
    if (complete)
    {
      lv_label_set_text(flash_step_label_, "DONE");
    }
    else if (failed)
    {
      lv_label_set_text(flash_step_label_, "FAILED");
    }
    else if (status.phase == UpdatePhase::kInstalling ||
             status.phase == UpdatePhase::kVerifying ||
             status.phase == UpdatePhase::kRebooting)
    {
      lv_label_set_text(flash_step_label_, "STEP 2/2");
    }
    else
    {
      lv_label_set_text(flash_step_label_, "STEP 1/2");
    }
  }
  else
  {
    lv_label_set_text(flash_step_label_, "SWD");
  }
  if (complete)
  {
    lv_label_set_text(flash_status_label_, "烧录完成");
  }
  else if (failed)
  {
    lv_label_set_text(flash_status_label_, "烧录失败");
  }
  else
  {
    const char* phase_text = "正在烧录";
    switch (status.phase)
    {
      case UpdatePhase::kPreparing:
        phase_text = "正在准备";
        break;
      case UpdatePhase::kErasing:
        phase_text = "正在擦除";
        break;
      case UpdatePhase::kVerifying:
        phase_text = "正在校验";
        break;
      case UpdatePhase::kRebooting:
        phase_text = "正在重启";
        break;
      case UpdatePhase::kInstalling:
        phase_text = "正在安装";
        break;
      default:
        break;
    }
    lv_label_set_text(flash_status_label_, phase_text);
  }
  lv_obj_set_style_text_color(flash_status_label_, lv_color_hex(color), 0);

  const uint8_t percent = status.active ? status.percent : (complete ? 100U : status.percent);
  lv_arc_set_value(flash_arc_, percent);
  if (complete)
  {
    lv_obj_set_hidden(flash_percent_label_, true);
    lv_obj_set_hidden(flash_check_, false);
  }
  else
  {
    char text[16];
    std::snprintf(text, sizeof(text), "%u%%", static_cast<unsigned>(percent));
    lv_label_set_text(flash_percent_label_, text);
    lv_obj_set_hidden(flash_percent_label_, false);
    lv_obj_set_hidden(flash_check_, true);
  }

  char text[48];
  if (status.phase == UpdatePhase::kInstalling && status.total != 0U)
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
  lv_label_set_text(flash_bytes_label_, text);

  if (status.phase == UpdatePhase::kInstalling && status.total != 0U)
  {
    std::snprintf(text, sizeof(text), "共 %.1f s", status.total / 1000.0);
  }
  else if (status.total != 0U)
  {
    std::snprintf(text, sizeof(text), "共 %.1f KiB", status.total / 1024.0);
  }
  else
  {
    std::snprintf(text, sizeof(text), "N32 烧录");
  }
  lv_label_set_text(flash_total_label_, text);

  /*
   * 任务运行中显示阶段/总量文字；完成或失败后隐藏它们并显示“返回”确认区。
   * 这里不启动任何自动返回计时器：完成页必须持续显示，由用户单击返回主页。
   */
  lv_obj_set_hidden(flash_total_label_, !status.active);
  lv_obj_set_hidden(flash_return_box_, status.active);
  lv_obj_set_hidden(flash_return_label_, status.active);
}

UiDashboard::Page UiDashboard::IndexToPage(uint8_t index)
{
  switch (index % 4U)
  {
    case 0:
      return Page::kHome;
    case 1:
      return Page::kNetwork;
    case 2:
      return Page::kInterfaces;
    default:
      return Page::kMemory;
  }
}

UiDashboard::Page UiDashboard::ParentPage(Page page)
{
  switch (page)
  {
    case Page::kPassword:
      return Page::kNetwork;
    case Page::kClients:
      return Page::kNetwork;
    case Page::kClientConfirm:
      return Page::kClients;
    case Page::kPort:
      return Page::kInterfaces;
    case Page::kDeviceInfo:
      return Page::kHome;
    default:
      return Page::kHome;
  }
}

uint8_t UiDashboard::PageToIndex(Page page)
{
  switch (page)
  {
    case Page::kNetwork:
      return 1;
    case Page::kInterfaces:
      return 2;
    case Page::kMemory:
      return 3;
    default:
      return 0;
  }
}

void UiDashboard::SetScreenAnimationEaseOut(lv_obj_t* screen)
{
  lv_anim_t* animation = lv_anim_get(screen, nullptr);
  if (animation != nullptr)
  {
    lv_anim_set_path_cb(animation, lv_anim_path_ease_out);
  }
}

bool UiDashboard::InRect(uint16_t x, uint16_t y, int left, int top, int width,
                         int height)
{
  return x >= left && y >= top && x < left + width && y < top + height;
}

void UiDashboard::OnDataTimer(lv_timer_t* timer)
{
  static_cast<UiDashboard*>(lv_timer_get_user_data(timer))->UpdateData();
}

void UiDashboard::OnUpdateTimer(lv_timer_t* timer)
{
  static_cast<UiDashboard*>(lv_timer_get_user_data(timer))->UpdateFirmwarePage();
}

void UiDashboard::OnTouchTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  self->HandleTouch(self->touch_.Poll());
}

void UiDashboard::SetBootProgress(int width)
{
  if (boot_progress_fill_ == nullptr || boot_progress_dot_ == nullptr)
  {
    return;
  }
  width = std::clamp(width, 0, kBootTrackWidth);
  lv_obj_set_width(boot_progress_fill_, width);
  lv_obj_set_hidden(boot_progress_fill_, width == 0);
  lv_obj_set_x(boot_progress_dot_, kBootTrackX + width - kBootDotSize / 2);
}

void UiDashboard::OnBootTimer(lv_timer_t* timer)
{
  auto* self = static_cast<UiDashboard*>(lv_timer_get_user_data(timer));
  const uint32_t raw_elapsed = TickMs() - self->boot_started_ms_;
  const uint32_t elapsed =
      std::min<uint32_t>(raw_elapsed, kBootProgressMs);
  const int width =
      static_cast<int>(static_cast<uint64_t>(kBootTrackWidth) * elapsed /
                       kBootProgressMs);
  if (width != self->boot_progress_width_)
  {
    self->boot_progress_width_ = width;
    self->SetBootProgress(width);
  }
  if (raw_elapsed >= kBootProgressMs + kBootFullFrameTimeoutMs)
  {
    self->FinishBootAnimation();
  }
}

void UiDashboard::FinishBootAnimation()
{
  if (boot_screen_ == nullptr || boot_transition_pending_)
  {
    return;
  }
  boot_transition_pending_ = true;
  if (lv_async_call(&UiDashboard::FinishBootAnimationAsync, this) != LV_RESULT_OK)
  {
    boot_transition_pending_ = false;
  }
}

void UiDashboard::FinishBootAnimationAsync(void* ctx)
{
  auto* self = static_cast<UiDashboard*>(ctx);
  if (self->boot_screen_ == nullptr)
  {
    return;
  }
  if (self->boot_timer_ != nullptr)
  {
    lv_timer_delete(self->boot_timer_);
    self->boot_timer_ = nullptr;
  }
  if (!self->display_on_)
  {
    self->display_on_ = self->display_.DisplayOn();
  }
  // 满进度条已经由 DMA 写完，再淡入主页；旧开机页在动画结束后自动删除。
  // The full progress frame has been written by DMA; fade in the home page and let
  // LVGL delete the old boot screen when the transition completes.
  self->page_ = Page::kHome;
  lv_obj_t* home_page = self->pages_[static_cast<size_t>(Page::kHome)];
  lv_screen_load_anim(home_page, LV_SCREEN_LOAD_ANIM_FADE_IN,
                      kBootTransitionMs, 0, true);
  SetScreenAnimationEaseOut(home_page);
  self->boot_screen_ = nullptr;
  self->boot_progress_fill_ = nullptr;
  self->boot_progress_dot_ = nullptr;
  self->boot_transition_pending_ = false;
}

void UiDashboard::Run()
{
  for (int index = 0; index < 500 && !display_.IsReady(); ++index)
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
  lv_display_set_buffers(display_driver_, draw_buffer_[0], draw_buffer_[1],
                         sizeof(draw_buffer_[0]),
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
  boot_timer_ =
      lv_timer_create(&UiDashboard::OnBootTimer, kBootProgressPeriodMs, this);
  boot_started_ms_ = TickMs();
  boot_progress_width_ = 0;
  SetBootProgress(0);
  ESP_LOGI(kTag, "LVGL touch dashboard ready");

  for (;;)
  {
    const uint32_t wait_ms = lv_timer_handler();
    vTaskDelay(pdMS_TO_TICKS(
        wait_ms > kHandlerMaxSleepMs
            ? kHandlerMaxSleepMs
            : (wait_ms == 0U ? 1U : wait_ms)));
    if (!display_on_ &&
        boot_first_frame_done_.exchange(false, std::memory_order_acq_rel))
    {
      display_on_ = display_.DisplayOn();
      if (!display_on_)
      {
        ESP_LOGE(kTag, "display enable failed");
      }
    }
    if (boot_screen_ != nullptr && boot_progress_width_ >= kBootTrackWidth &&
        boot_full_frame_done_.exchange(false, std::memory_order_acq_rel))
    {
      FinishBootAnimation();
    }
  }
}

}  // namespace XrDap
