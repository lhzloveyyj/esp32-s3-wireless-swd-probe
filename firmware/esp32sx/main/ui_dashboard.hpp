// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "config.hpp"
#include "lvgl.h"
#include "touch_cst816d.hpp"

namespace XrDap
{

class St7789Display;

/// 320x172 触控状态界面：主页、网络、接口、内存和 N32 更新状态。
class UiDashboard
{
 public:
  UiDashboard(St7789Display& display, Cst816dTouch& touch);
  bool Start(int core);

 private:
  enum class Page : uint8_t
  {
    kHome,
    kNetwork,
    kPassword,
    kClients,
    kClientConfirm,
    kInterfaces,
    kPort,
    kMemory,
    kFlash,
    kCount,
  };

  static constexpr size_t kPageCount = static_cast<size_t>(Page::kCount);
  static constexpr size_t kPortCount = 4;
  static constexpr size_t kClientCount = Config::kSoftApMaxClients;
  static constexpr size_t kPasswordLength = 8;

  static void TaskEntry(void* arg);
  static void Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels);
  static void FlushDone(void* ctx);
  static void BootFlushDone(void* ctx);
  static void BootFullFlushDone(void* ctx);
  static void FinishBootAnimationAsync(void* ctx);
  static void OnDataTimer(lv_timer_t* timer);
  static void OnUpdateTimer(lv_timer_t* timer);
  static void OnTouchTimer(lv_timer_t* timer);
  static void OnBootTimer(lv_timer_t* timer);

  void Run();
  void BuildUi();
  void BuildHomePage();
  void BuildNetworkPage();
  void BuildPasswordPage();
  void BuildClientsPage();
  void BuildClientConfirmPage();
  void BuildInterfacesPage();
  void BuildPortPage();
  void BuildMemoryPage();
  void BuildFlashPage();

  void ShowPage(Page page);
  void ShowPort(uint8_t index);
  void NavigateMain(int delta);
  void ReturnFromSubpage();
  void SetPasswordVisible(bool visible);
  void HandleTouch(const TouchEvent& event);
  void HandleTap(uint16_t x, uint16_t y);
  void UpdateData();
  void UpdateFirmwarePage();
  void SetBootProgress(int width);
  void FinishBootAnimation();

  static Page IndexToPage(uint8_t index);
  static Page ParentPage(Page page);
  static uint8_t PageToIndex(Page page);
  static void SetScreenAnimationEaseOut(lv_obj_t* screen);
  static bool InRect(uint16_t x, uint16_t y, int left, int top, int width,
                     int height);

  St7789Display& display_;
  Cst816dTouch& touch_;
  int core_ = 0;
  bool started_ = false;
  bool boot_transition_pending_ = false;
  bool display_on_ = false;
  std::atomic<bool> boot_first_frame_done_{false};
  std::atomic<bool> boot_full_frame_done_{false};
  Page page_ = Page::kHome;
  Page flash_return_page_ = Page::kHome;
  uint8_t port_index_ = 0;
  bool password_visible_ = false;
  uint32_t password_hide_at_ms_ = 0;
  bool flash_result_pending_ = false;
  bool flash_result_handled_ = false;
  uint32_t flash_release_ms_ = 0;
  uint32_t update_generation_ = 0;

  lv_display_t* display_driver_ = nullptr;
  lv_obj_t* boot_screen_ = nullptr;
  lv_obj_t* boot_progress_fill_ = nullptr;
  lv_obj_t* boot_progress_dot_ = nullptr;
  lv_obj_t* pages_[kPageCount] = {};

  lv_obj_t* clients_label_ = nullptr;
  lv_obj_t* voltage_label_ = nullptr;
  lv_obj_t* heap_label_ = nullptr;
  lv_obj_t* psram_label_ = nullptr;
  lv_obj_t* flash_label_ = nullptr;

  lv_obj_t* password_value_label_ = nullptr;
  lv_obj_t* password_dots_[kPasswordLength] = {};
  lv_obj_t* eye_icon_ = nullptr;
  lv_obj_t* eye_off_icon_ = nullptr;

  lv_obj_t* port_title_label_ = nullptr;
  lv_obj_t* port_value_label_ = nullptr;

  lv_obj_t* flash_mode_label_ = nullptr;
  lv_obj_t* flash_mode_dot_ = nullptr;
  lv_obj_t* flash_status_label_ = nullptr;
  lv_obj_t* flash_percent_label_ = nullptr;
  lv_obj_t* flash_bytes_label_ = nullptr;
  lv_obj_t* flash_total_label_ = nullptr;
  lv_obj_t* flash_arc_ = nullptr;
  lv_obj_t* flash_check_ = nullptr;
  uint32_t flash_indicator_color_ = 0;

  lv_obj_t* network_clients_label_ = nullptr;
  lv_obj_t* clients_title_label_ = nullptr;
  lv_obj_t* clients_count_label_ = nullptr;
  lv_obj_t* clients_empty_label_ = nullptr;
  lv_obj_t* client_row_boxes_[kClientCount] = {};
  lv_obj_t* client_ip_labels_[kClientCount] = {};
  lv_obj_t* client_mac_labels_[kClientCount] = {};
  lv_obj_t* client_rssi_labels_[kClientCount] = {};
  lv_obj_t* client_action_boxes_[kClientCount] = {};
  lv_obj_t* client_action_labels_[kClientCount] = {};
  lv_obj_t* client_confirm_mac_label_ = nullptr;
  uint8_t client_confirm_mac_[6] = {};
  uint8_t active_client_macs_[kClientCount][6] = {};
  size_t active_client_count_ = 0;
  bool client_confirm_valid_ = false;
  bool clients_show_blocked_ = false;

  lv_timer_t* data_timer_ = nullptr;
  lv_timer_t* update_timer_ = nullptr;
  lv_timer_t* touch_timer_ = nullptr;
  lv_timer_t* boot_timer_ = nullptr;
  uint32_t boot_started_ms_ = 0;
  int boot_progress_width_ = -1;

  static constexpr uint32_t kBootProgressMs = 1000;
  static constexpr uint32_t kBootProgressPeriodMs = 8;
  static constexpr uint32_t kBootFullFrameTimeoutMs = 1000;
  static constexpr uint32_t kBootTransitionMs = 480;
  static constexpr uint32_t kPageTransitionMs = 300;
  static constexpr int kDrawBufferLines = 32;
  static constexpr size_t kDrawBufferSize =
      Config::kDisplayWidth * kDrawBufferLines * sizeof(uint16_t);
  alignas(64) uint8_t draw_buffer_[2][kDrawBufferSize] = {};
};

}  // namespace XrDap
