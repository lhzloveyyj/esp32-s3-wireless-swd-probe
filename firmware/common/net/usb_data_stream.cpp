// SPDX-License-Identifier: Apache-2.0
#include "usb_data_stream.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "config.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "n32_update_status.hpp"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "usb_data";
constexpr uint16_t kDeviceVid = 0x19F5;
constexpr uint16_t kDevicePid = 0x5741;
constexpr uint32_t kOpenTimeoutMs = 1000;
constexpr size_t kInBufferSize = 256;
constexpr size_t kOutBufferSize = 64;
constexpr size_t kRawStreamPsramSize = 1024 * 1024;
constexpr size_t kRawStreamInternalSize = 32 * 1024;
constexpr size_t kOtaStreamPsramSize = 32 * 1024;
constexpr size_t kOtaStreamInternalSize = 4 * 1024;
constexpr size_t kReadSize = 8192;
constexpr uint32_t kReadTimeoutMs = 20;
constexpr uint32_t kBatchDelayMs = 2;
constexpr uint32_t kServerStack = 12288;
constexpr uint32_t kOtaStack = 8192;
constexpr uint32_t kHostStack = 6144;
constexpr uint32_t kOpenStack = 6144;
constexpr unsigned kServerPriority = 7;
constexpr unsigned kHostPriority = 20;
constexpr unsigned kOpenPriority = 5;
constexpr uint8_t kSlipStart = 0xC0;
constexpr uint8_t kSlipEnd = 0xD0;
constexpr uint8_t kSlipEsc = 0xDB;
constexpr uint8_t kOtaTest = 0x01;
constexpr uint8_t kOtaNewFirmware = 0x38;
constexpr uint8_t kOtaTransferFirmware = 0x39;
constexpr uint8_t kOtaUpdateComplete = 0xA2;
constexpr size_t kOtaProgressBufferSize = 2304;
constexpr uint32_t kOtaInstallEstimateMs = 30000;

StreamBufferHandle_t s_raw_stream = nullptr;
StreamBufferHandle_t s_ota_stream = nullptr;
SemaphoreHandle_t s_disconnected = nullptr;
SemaphoreHandle_t s_device_lock = nullptr;
cdc_acm_dev_hdl_t s_device = nullptr;
volatile bool s_client_active = false;
volatile bool s_ota_active = false;

uint8_t Crc8(const uint8_t* data, size_t len)
{
  uint16_t crc = 0;
  for (size_t i = 0; i < len; ++i)
  {
    crc ^= static_cast<uint16_t>(data[i] << 8);
    for (int bit = 0; bit < 8; ++bit)
    {
      if ((crc & 0x8000U) != 0U)
      {
        crc ^= static_cast<uint16_t>(0x1070U << 3);
      }
      crc = static_cast<uint16_t>(crc << 1);
    }
  }
  return static_cast<uint8_t>(crc >> 8);
}

/// 只旁路解析 N32 USB OTA 的 SLIP 帧，不改变原始双向中继 / Parse N32 USB OTA SLIP frames
/// only for progress; the raw bidirectional relay remains unchanged.
class OtaProgressParser
{
 public:
  void FeedPc(const uint8_t* data, size_t len)
  {
    Feed(data, len, false);
  }

  void FeedN32(const uint8_t* data, size_t len)
  {
    Feed(data, len, true);
  }

  void End()
  {
    if (active_ && !installing_)
    {
      N32UpdateStatus::Finish(false);
    }
    active_ = false;
    installing_ = false;
  }

 private:
  enum class State : uint8_t
  {
    kWait,
    kPayload,
    kEscape,
  };

  static uint32_t ReadLe32(const uint8_t* data)
  {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
  }

  void Feed(const uint8_t* data, size_t len, bool from_n32)
  {
    for (size_t i = 0; i < len; ++i)
    {
      const uint8_t value = data[i];
      if (value == kSlipStart)
      {
        state_ = State::kPayload;
        payload_len_ = 0U;
        continue;
      }
      if (state_ == State::kWait)
      {
        continue;
      }
      if (value == kSlipEsc)
      {
        state_ = State::kEscape;
        continue;
      }
      if (value == kSlipEnd)
      {
        ProcessFrame(from_n32);
        state_ = State::kWait;
        payload_len_ = 0U;
        continue;
      }
      if (state_ == State::kEscape)
      {
        if (value == 0xDC)
        {
          Append(kSlipStart);
        }
        else if (value == 0xDD)
        {
          Append(kSlipEsc);
        }
        else if (value == 0xDE)
        {
          Append(kSlipEnd);
        }
        state_ = State::kPayload;
      }
      else
      {
        Append(value);
      }
    }
  }

  void Append(uint8_t value)
  {
    if (payload_len_ < sizeof(payload_))
    {
      payload_[payload_len_++] = value;
    }
    else
    {
      payload_len_ = sizeof(payload_) + 1U;
    }
  }

  void ProcessFrame(bool from_n32)
  {
    if (payload_len_ < 2U || payload_len_ > sizeof(payload_))
    {
      return;
    }
    const size_t body_len = payload_len_ - 2U;
    if (Crc8(payload_ + 1U, body_len) != payload_[payload_len_ - 1U])
    {
      return;
    }

    const uint8_t type = payload_[0];
    const uint8_t* body = payload_ + 1U;
    if (!from_n32)
    {
      if (type == kOtaNewFirmware && body_len < 63U)
      {
        char json[64];
        std::memcpy(json, body, body_len);
        json[body_len] = '\0';
        const char* length_text = std::strstr(json, "\"fw_len\":");
        if (length_text != nullptr)
        {
          length_text += std::strlen("\"fw_len\":");
          const uint32_t total =
              static_cast<uint32_t>(std::strtoul(length_text, nullptr, 10));
          if (total != 0U)
          {
            total_ = total;
            done_ = 0U;
            pending_done_ = 0U;
            active_ = true;
            installing_ = false;
            N32UpdateStatus::Begin(UpdateMode::kUsbOta, UpdatePhase::kErasing, total);
          }
        }
      }
      else if (type == kOtaTransferFirmware && body_len >= 10U)
      {
        const uint32_t total = ReadLe32(body);
        const uint32_t offset = ReadLe32(body + 4U);
        const uint16_t size =
            static_cast<uint16_t>(body[8]) | static_cast<uint16_t>(body[9] << 8);
        if (total != 0U)
        {
          total_ = total;
          pending_done_ = offset + size;
          if (pending_done_ > total_)
          {
            pending_done_ = total_;
          }
        }
      }
      return;
    }

    if (type == kOtaUpdateComplete)
    {
      N32UpdateStatus::Finish(true);
      active_ = false;
      installing_ = false;
      return;
    }
    if (type == kOtaTest)
    {
      const N32UpdateSnapshot status = N32UpdateStatus::Get();
      if (body_len >= 1U && body[0] != 0U && status.active &&
          status.phase == UpdatePhase::kInstalling)
      {
        N32UpdateStatus::Finish(true);
        active_ = false;
        installing_ = false;
      }
      return;
    }
    if (body_len < 1U)
    {
      return;
    }
    if (type == kOtaNewFirmware)
    {
      if (body[0] != 0U)
      {
        N32UpdateStatus::Finish(false);
        active_ = false;
      }
      else if (active_)
      {
        N32UpdateStatus::Set(UpdatePhase::kProgramming, 0U, 0U, total_);
      }
    }
    else if (type == kOtaTransferFirmware)
    {
      if (body[0] != 0U)
      {
        N32UpdateStatus::Finish(false);
        active_ = false;
      }
      else if (active_ && total_ != 0U)
      {
        done_ = pending_done_;
        const uint8_t percent =
            static_cast<uint8_t>(static_cast<uint64_t>(done_) * 100U / total_);
        if (done_ >= total_)
        {
          installing_ = true;
          N32UpdateStatus::BeginInstall(kOtaInstallEstimateMs);
        }
        else
        {
          N32UpdateStatus::Set(UpdatePhase::kProgramming, percent, done_, total_);
        }
      }
    }
  }

  State state_ = State::kWait;
  uint8_t payload_[kOtaProgressBufferSize] = {};
  size_t payload_len_ = 0U;
  uint32_t total_ = 0U;
  uint32_t done_ = 0U;
  uint32_t pending_done_ = 0U;
  bool active_ = false;
  bool installing_ = false;
};

bool SendAll(int fd, const uint8_t* data, size_t len)
{
  while (len != 0U)
  {
    const int sent = send(fd, data, len, 0);
    if (sent <= 0)
    {
      if (sent < 0 && errno == EINTR)
      {
        continue;
      }
      return false;
    }
    data += sent;
    len -= static_cast<size_t>(sent);
  }
  return true;
}

bool ClientClosed(int fd)
{
  uint8_t ignored = 0;
  const int received = recv(fd, &ignored, sizeof(ignored), MSG_DONTWAIT);
  if (received == 0)
  {
    return true;
  }
  return received < 0 && errno != EAGAIN && errno != EWOULDBLOCK;
}

int Listen(uint16_t port)
{
  const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (fd < 0)
  {
    return -1;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(port);
  if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(fd, 1) != 0)
  {
    close(fd);
    return -1;
  }
  return fd;
}

bool UsbWrite(const uint8_t* data, size_t len, uint32_t timeout_ms)
{
  if (data == nullptr || len == 0U)
  {
    return false;
  }
  cdc_acm_dev_hdl_t device = nullptr;
  if (xSemaphoreTake(s_device_lock, portMAX_DELAY) == pdTRUE)
  {
    device = s_device;
    xSemaphoreGive(s_device_lock);
  }
  if (device == nullptr)
  {
    return false;
  }
  return cdc_acm_host_data_tx_blocking(device, data, len, timeout_ms) == ESP_OK;
}

void ConfigureSocket(int fd)
{
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  const timeval timeout{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

void ServeClient(int fd)
{
  ConfigureSocket(fd);
  xStreamBufferReset(s_raw_stream);
  s_client_active = true;

  static uint8_t buffer[kReadSize];
  while (true)
  {
    int received =
        static_cast<int>(xStreamBufferReceive(s_raw_stream, buffer, sizeof(buffer),
                                              pdMS_TO_TICKS(kReadTimeoutMs)));
    if (received > 0)
    {
      vTaskDelay(pdMS_TO_TICKS(kBatchDelayMs));
      while (received < static_cast<int>(sizeof(buffer)))
      {
        const int more =
            static_cast<int>(xStreamBufferReceive(s_raw_stream, buffer + received,
                                                  sizeof(buffer) - static_cast<size_t>(received),
                                                  0));
        if (more <= 0)
        {
          break;
        }
        received += more;
      }
      if (!SendAll(fd, buffer, static_cast<size_t>(received)))
      {
        break;
      }
    }
    else if (ClientClosed(fd))
    {
      break;
    }
  }

  s_client_active = false;
  xStreamBufferReset(s_raw_stream);
}

bool DataCallback(const uint8_t* data, size_t len, void*)
{
  if (data == nullptr || len == 0U)
  {
    return true;
  }
  if (s_client_active && s_raw_stream != nullptr)
  {
    (void)xStreamBufferSend(s_raw_stream, data, len, 0);
  }
  if (s_ota_active && s_ota_stream != nullptr)
  {
    (void)xStreamBufferSend(s_ota_stream, data, len, 0);
  }
  return true;
}

void ServeOtaClient(int fd)
{
  ConfigureSocket(fd);
  xStreamBufferReset(s_ota_stream);
  s_ota_active = true;
  OtaProgressParser progress;

  static uint8_t buffer[2048];
  while (true)
  {
    bool activity = false;
    int received = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
    if (received == 0)
    {
      break;
    }
    if (received < 0)
    {
      if (errno != EAGAIN && errno != EWOULDBLOCK)
      {
        break;
      }
      received = 0;
    }
    if (received > 0)
    {
      if (!UsbWrite(buffer, static_cast<size_t>(received), 1000))
      {
        ESP_LOGW(kTag, "N32 USB OTA write failed");
        break;
      }
      progress.FeedPc(buffer, static_cast<size_t>(received));
      activity = true;
    }

    const int usb_received =
        static_cast<int>(xStreamBufferReceive(s_ota_stream, buffer, sizeof(buffer), 0));
    if (usb_received > 0)
    {
      activity = true;
      progress.FeedN32(buffer, static_cast<size_t>(usb_received));
      if (!SendAll(fd, buffer, static_cast<size_t>(usb_received)))
      {
        break;
      }
    }
    if (!activity)
    {
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }

  progress.End();
  s_ota_active = false;
  xStreamBufferReset(s_ota_stream);
}

void OtaServerTask(void*)
{
  const int listen_fd = Listen(Config::kUsbOtaTcpPort);
  if (listen_fd < 0)
  {
    ESP_LOGE(kTag, "OTA TCP listen %u failed: errno=%d", Config::kUsbOtaTcpPort,
             errno);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  ESP_LOGI(kTag, "N32 USB OTA relay ready: tcp://192.168.4.1:%u",
           Config::kUsbOtaTcpPort);
  for (;;)
  {
    const int fd = accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
    {
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    ServeOtaClient(fd);
    shutdown(fd, SHUT_RDWR);
    close(fd);
  }
}

void DeviceEventCallback(const cdc_acm_host_dev_event_data_t* event, void*)
{
  if (event == nullptr || event->type != CDC_ACM_HOST_DEVICE_DISCONNECTED)
  {
    return;
  }

  bool was_current = false;
  if (xSemaphoreTake(s_device_lock, portMAX_DELAY) == pdTRUE)
  {
    if (event->data.cdc_hdl == s_device)
    {
      s_device = nullptr;
      was_current = true;
    }
    xSemaphoreGive(s_device_lock);
  }
  if (was_current)
  {
    (void)cdc_acm_host_close(event->data.cdc_hdl);
    xSemaphoreGive(s_disconnected);
    ESP_LOGI(kTag, "N32 USB CDC disconnected");
  }
}

void HostEventTask(void*)
{
  for (;;)
  {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
    if ((flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) != 0U)
    {
      usb_host_device_free_all();
    }
  }
}

void OpenTask(void*)
{
  const cdc_acm_host_device_config_t config = {
      .connection_timeout_ms = kOpenTimeoutMs,
      .out_buffer_size = kOutBufferSize,
      .in_buffer_size = kInBufferSize,
      .event_cb = DeviceEventCallback,
      .data_cb = DataCallback,
      .user_arg = nullptr,
  };

  int64_t last_log_us = 0;
  for (;;)
  {
    cdc_acm_dev_hdl_t device = nullptr;
    const esp_err_t err =
        cdc_acm_host_open(kDeviceVid, kDevicePid, 0, &config, &device);
    if (err == ESP_OK)
    {
      (void)xSemaphoreTake(s_device_lock, portMAX_DELAY);
      s_device = device;
      (void)xSemaphoreGive(s_device_lock);
      ESP_LOGI(kTag, "N32 USB CDC connected: %04X:%04X", kDeviceVid, kDevicePid);
      (void)xSemaphoreTake(s_disconnected, portMAX_DELAY);
      continue;
    }

    const int64_t now_us = esp_timer_get_time();
    if (last_log_us == 0 || now_us - last_log_us >= 10LL * 1000 * 1000)
    {
      last_log_us = now_us;
      ESP_LOGI(kTag, "waiting for N32 USB CDC: %s", esp_err_to_name(err));
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
}  // namespace

bool UsbDataStream::Start(int core)
{
  if (started_)
  {
    return true;
  }
  started_ = true;
  core_ = core;
  return xTaskCreatePinnedToCoreWithCaps(
             &UsbDataStream::TaskEntry, "usb_data", kServerStack, this, kServerPriority,
             nullptr, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void UsbDataStream::TaskEntry(void* arg)
{
  static_cast<UsbDataStream*>(arg)->Run();
}

void UsbDataStream::Run()
{
  s_disconnected = xSemaphoreCreateBinary();
  s_device_lock = xSemaphoreCreateMutex();
#if CONFIG_SPIRAM
  s_raw_stream =
      xStreamBufferCreateWithCaps(kRawStreamPsramSize, 1,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (s_raw_stream == nullptr)
  {
    s_raw_stream = xStreamBufferCreate(kRawStreamInternalSize, 1);
  }
#if CONFIG_SPIRAM
  s_ota_stream =
      xStreamBufferCreateWithCaps(kOtaStreamPsramSize, 1,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (s_ota_stream == nullptr)
  {
    s_ota_stream = xStreamBufferCreate(kOtaStreamInternalSize, 1);
  }
  if (s_disconnected == nullptr || s_device_lock == nullptr || s_raw_stream == nullptr ||
      s_ota_stream == nullptr)
  {
    ESP_LOGE(kTag, "USB data synchronization allocation failed");
    vTaskDeleteWithCaps(nullptr);
    return;
  }

  usb_host_config_t host_config = {};
  host_config.skip_phy_setup = false;
  host_config.intr_flags = ESP_INTR_FLAG_LEVEL1;
  esp_err_t err = usb_host_install(&host_config);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "usb_host_install failed: %s", esp_err_to_name(err));
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  if (xTaskCreatePinnedToCoreWithCaps(HostEventTask, "usb_host", kHostStack, nullptr,
                                      kHostPriority, nullptr, core_,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
  {
    ESP_LOGE(kTag, "USB host event task creation failed");
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  err = cdc_acm_host_install(nullptr);
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "cdc_acm_host_install failed: %s", esp_err_to_name(err));
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  if (xTaskCreatePinnedToCoreWithCaps(OpenTask, "usb_open", kOpenStack, nullptr,
                                      kOpenPriority, nullptr, core_,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
  {
    ESP_LOGE(kTag, "USB CDC open task creation failed");
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  if (xTaskCreatePinnedToCoreWithCaps(OtaServerTask, "usb_ota", kOtaStack, nullptr,
                                      kServerPriority, nullptr, core_,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
  {
    ESP_LOGE(kTag, "USB OTA server task creation failed");
  }

  const int listen_fd = Listen(Config::kUsbDataTcpPort);
  if (listen_fd < 0)
  {
    ESP_LOGE(kTag, "TCP listen %u failed: errno=%d", Config::kUsbDataTcpPort, errno);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  ESP_LOGI(kTag, "N32 USB data ready: tcp://192.168.4.1:%u", Config::kUsbDataTcpPort);

  for (;;)
  {
    const int fd = accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
    {
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    ServeClient(fd);
    shutdown(fd, SHUT_RDWR);
    close(fd);
  }
}

}  // namespace XrDap
