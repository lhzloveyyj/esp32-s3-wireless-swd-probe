// SPDX-License-Identifier: Apache-2.0
#include "touch_test_ui.hpp"

#include <cstdio>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "st7789_display.hpp"
#include "touch_cst816d.hpp"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "touch-ui";
constexpr uint32_t kStackSize = 12 * 1024;
constexpr unsigned kPriority = 6;
constexpr uint32_t kTouchPeriodMs = 20;
constexpr uint32_t kHandlerMaxSleepMs = 2;
constexpr uint32_t kBackground = 0x151E18;
constexpr uint32_t kHeader = 0x0E1610;
constexpr uint32_t kInk = 0xEFF4EB;
constexpr uint32_t kDim = 0xAAB7A7;
constexpr uint32_t kAccent = 0xD4F36C;
constexpr uint32_t kSurface = 0x202922;
constexpr uint32_t kEdge = 0x374437;
constexpr uint32_t kHairline = 0x304030;
constexpr uint32_t kPressedInk = 0x151E18;

uint32_t TickMs()
{
  return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void AlignRight(lv_obj_t* label, int width, int right, int y)
{
  lv_obj_set_width(label, width);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_align(label, LV_ALIGN_TOP_RIGHT, -right, y);
}
}  // namespace

TouchTestUi::TouchTestUi(St7789Display& display, Cst816dTouch& touch)
    : display_(display), touch_(touch)
{
}

bool TouchTestUi::Start(int core)
{
  return xTaskCreatePinnedToCoreWithCaps(
             &TouchTestUi::TaskEntry, "touch_ui", kStackSize, this, kPriority, nullptr, core,
             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void TouchTestUi::TaskEntry(void* arg) { static_cast<TouchTestUi*>(arg)->Run(); }

void TouchTestUi::Flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels)
{
  auto* self = static_cast<TouchTestUi*>(lv_display_get_user_data(display));
  (void)self->display_.DrawBitmap(area->x1, area->y1, area->x2 + 1, area->y2 + 1,
                                  pixels);
  lv_display_flush_ready(display);
}

void TouchTestUi::CreateButton(uint8_t index, int x, int y, const char* title)
{
  Button& button = buttons_[index];
  button.x = x;
  button.y = y;
  button.width = 96;
  button.height = 72;
  button.object = lv_obj_create(page_);
  lv_obj_set_pos(button.object, x, y);
  lv_obj_set_size(button.object, button.width, button.height);
  lv_obj_set_style_bg_color(button.object, lv_color_hex(kSurface), 0);
  lv_obj_set_style_bg_opa(button.object, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(button.object, lv_color_hex(kEdge), 0);
  lv_obj_set_style_border_width(button.object, 2, 0);
  lv_obj_set_style_radius(button.object, 7, 0);
  lv_obj_set_style_pad_all(button.object, 0, 0);
  lv_obj_set_scrollbar_mode(button.object, LV_SCROLLBAR_MODE_OFF);

  button.label = lv_label_create(button.object);
  lv_label_set_text(button.label, title);
  lv_obj_set_style_text_color(button.label, lv_color_hex(kInk), 0);
  lv_obj_set_style_text_font(button.label, &lv_font_montserrat_14, 0);
  lv_obj_align(button.label, LV_ALIGN_CENTER, 0, -13);

  button.count = lv_label_create(button.object);
  lv_label_set_text(button.count, "0");
  lv_obj_set_style_text_color(button.count, lv_color_hex(kAccent), 0);
  lv_obj_set_style_text_font(button.count, &lv_font_montserrat_18, 0);
  lv_obj_align(button.count, LV_ALIGN_CENTER, 0, 15);
}

void TouchTestUi::BuildUi()
{
  page_ = lv_obj_create(nullptr);
  lv_obj_set_size(page_, Config::kDisplayWidth, Config::kDisplayHeight);
  lv_obj_set_style_bg_color(page_, lv_color_hex(kBackground), 0);
  lv_obj_set_style_bg_opa(page_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(page_, 0, 0);
  lv_obj_set_style_pad_all(page_, 0, 0);
  lv_obj_set_scrollbar_mode(page_, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* header = lv_obj_create(page_);
  lv_obj_set_pos(header, 0, 0);
  lv_obj_set_size(header, Config::kDisplayWidth, 26);
  lv_obj_set_style_bg_color(header, lv_color_hex(kHeader), 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(header, lv_color_hex(kHairline), 0);
  lv_obj_set_style_border_width(header, 1, 0);
  lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_pad_all(header, 0, 0);
  lv_obj_set_scrollbar_mode(header, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* title = lv_label_create(header);
  lv_label_set_text(title, "TOUCH TEST");
  lv_obj_set_pos(title, 12, 6);
  lv_obj_set_style_text_color(title, lv_color_hex(kInk), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);

  lv_obj_t* controller = lv_label_create(header);
  lv_label_set_text(controller, "CST816D  I2C 0x15");
  lv_obj_set_style_text_color(controller, lv_color_hex(kDim), 0);
  lv_obj_set_style_text_font(controller, &lv_font_montserrat_10, 0);
  AlignRight(controller, 180, 12, 7);

  status_label_ = lv_label_create(page_);
  lv_label_set_text(status_label_, "TOUCH: IDLE");
  lv_obj_set_pos(status_label_, 12, 34);
  lv_obj_set_style_text_color(status_label_, lv_color_hex(kAccent), 0);
  lv_obj_set_style_text_font(status_label_, &lv_font_montserrat_10, 0);

  coordinate_label_ = lv_label_create(page_);
  lv_label_set_text(coordinate_label_, "X --   Y --");
  lv_obj_set_pos(coordinate_label_, 12, 48);
  lv_obj_set_style_text_color(coordinate_label_, lv_color_hex(kInk), 0);
  lv_obj_set_style_text_font(coordinate_label_, &lv_font_montserrat_14, 0);

  raw_label_ = lv_label_create(page_);
  lv_label_set_text(raw_label_, "RAW --, --");
  lv_obj_set_style_text_color(raw_label_, lv_color_hex(kDim), 0);
  lv_obj_set_style_text_font(raw_label_, &lv_font_montserrat_10, 0);
  AlignRight(raw_label_, 150, 12, 52);

  CreateButton(0, 10, 72, "TOUCH 1");
  CreateButton(1, 112, 72, "TOUCH 2");
  CreateButton(2, 214, 72, "TOUCH 3");

  lv_obj_t* hint = lv_label_create(page_);
  lv_label_set_text(hint, "PRESS A BUTTON - COUNT INCREMENTS ON EACH PRESS");
  lv_obj_set_pos(hint, 12, 153);
  lv_obj_set_style_text_color(hint, lv_color_hex(kDim), 0);
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_8, 0);
}

void TouchTestUi::SetActiveButton(int index)
{
  if (index == active_button_)
  {
    return;
  }
  for (int i = 0; i < 3; ++i)
  {
    const bool active = i == index;
    lv_obj_set_style_bg_color(buttons_[i].object,
                              lv_color_hex(active ? kAccent : kSurface), 0);
    lv_obj_set_style_border_color(buttons_[i].object,
                                  lv_color_hex(active ? kAccent : kEdge), 0);
    lv_obj_set_style_text_color(buttons_[i].label,
                                lv_color_hex(active ? kPressedInk : kInk), 0);
    lv_obj_set_style_text_color(buttons_[i].count,
                                lv_color_hex(active ? kPressedInk : kAccent), 0);
  }
  active_button_ = index;
}

void TouchTestUi::UpdateTouch()
{
  const TouchEvent event = touch_.Poll();
  const bool active = event.fingers != 0U;
  int hit = -1;
  if (active)
  {
    for (int i = 0; i < 3; ++i)
    {
      const Button& button = buttons_[i];
      if (event.x >= button.x && event.x < button.x + button.width &&
          event.y >= button.y && event.y < button.y + button.height)
      {
        hit = i;
        break;
      }
    }

    if (!touch_active_ && hit >= 0)
    {
      ++buttons_[hit].presses;
      char count[16];
      std::snprintf(count, sizeof(count), "%lu",
                    static_cast<unsigned long>(buttons_[hit].presses));
      lv_label_set_text(buttons_[hit].count, count);
    }

    char text[64];
    std::snprintf(text, sizeof(text), "X %3u   Y %3u",
                  static_cast<unsigned>(event.x),
                  static_cast<unsigned>(event.y));
    lv_label_set_text(coordinate_label_, text);
    std::snprintf(text, sizeof(text), "RAW %3u, %3u",
                  static_cast<unsigned>(event.raw_x),
                  static_cast<unsigned>(event.raw_y));
    lv_label_set_text(raw_label_, text);
    lv_label_set_text(status_label_,
                      hit >= 0 ? "TOUCH: BUTTON ACTIVE" : "TOUCH: ACTIVE");
  }
  else
  {
    lv_label_set_text(status_label_, "TOUCH: IDLE");
  }

  SetActiveButton(active ? hit : -1);
  touch_active_ = active;
}

void TouchTestUi::OnTouchTimer(lv_timer_t* timer)
{
  static_cast<TouchTestUi*>(lv_timer_get_user_data(timer))->UpdateTouch();
}

void TouchTestUi::Run()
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
  display_driver_ = lv_display_create(Config::kDisplayWidth, Config::kDisplayHeight);
  if (display_driver_ == nullptr)
  {
    ESP_LOGE(kTag, "LVGL display allocation failed");
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  lv_display_set_color_format(display_driver_, LV_COLOR_FORMAT_RGB565_SWAPPED);
  lv_display_set_buffers(display_driver_, draw_buffer_, nullptr, sizeof(draw_buffer_),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(display_driver_, &TouchTestUi::Flush);
  lv_display_set_user_data(display_driver_, this);
  lv_display_set_default(display_driver_);

  BuildUi();
  lv_screen_load(page_);
  touch_timer_ = lv_timer_create(&TouchTestUi::OnTouchTimer, kTouchPeriodMs, this);
  ESP_LOGI(kTag, "CST816D button test ready");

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
