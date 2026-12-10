// SPDX-License-Identifier: Apache-2.0
#include "usb_data_stream.hpp"

#include <cerrno>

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

StreamBufferHandle_t s_raw_stream = nullptr;
StreamBufferHandle_t s_ota_stream = nullptr;
SemaphoreHandle_t s_disconnected = nullptr;
SemaphoreHandle_t s_device_lock = nullptr;
cdc_acm_dev_hdl_t s_device = nullptr;
volatile bool s_client_active = false;
volatile bool s_ota_active = false;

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
      activity = true;
    }

    const int usb_received =
        static_cast<int>(xStreamBufferReceive(s_ota_stream, buffer, sizeof(buffer), 0));
    if (usb_received > 0)
    {
      activity = true;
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
