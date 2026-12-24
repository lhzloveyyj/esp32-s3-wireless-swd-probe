// SPDX-License-Identifier: Apache-2.0
#include "wireless_uart_bridge.hpp"

#include <cerrno>

#include "config.hpp"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "wireless_uart";
constexpr size_t kRxBufferSize = 8192;
constexpr size_t kTxBufferSize = 4096;
constexpr int kEventQueueSize = 16;
constexpr uint32_t kReadTimeoutMs = 10;
constexpr uint32_t kServerStack = 8192;
constexpr uint32_t kUplinkStack = 8192;
constexpr unsigned kServerPriority = 8;
constexpr unsigned kUplinkPriority = 8;
constexpr size_t kUartWriteChunk = 64;
constexpr uint32_t kUartWriteGapMs = 1;
}  // namespace

bool WirelessUartTcpBridge::Start(int core)
{
  if (started_)
  {
    return true;
  }
  started_ = true;
  core_ = core;
  return xTaskCreatePinnedToCoreWithCaps(
             &WirelessUartTcpBridge::ServerTaskEntry, "wireless_uart", kServerStack, this,
             kServerPriority, nullptr, core,
             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void WirelessUartTcpBridge::ServerTaskEntry(void* arg)
{
  static_cast<WirelessUartTcpBridge*>(arg)->Run();
}

void WirelessUartTcpBridge::UplinkTaskEntry(void* arg)
{
  auto* bridge = static_cast<WirelessUartTcpBridge*>(arg);
  const auto port = static_cast<uart_port_t>(Config::kWirelessUartPort);
  while (bridge->session_active_.load())
  {
    const int received =
        recv(bridge->session_fd_, bridge->uplink_buffer_, sizeof(bridge->uplink_buffer_), 0);
    if (received <= 0)
    {
      if (received < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      {
        continue;
      }
      break;
    }

    size_t output_len = 0;
    for (int i = 0; i < received; ++i)
    {
      const uint8_t byte = bridge->uplink_buffer_[i];
      if (bridge->telnet_skip_)
      {
        bridge->telnet_skip_ = false;
        continue;
      }
      if (bridge->telnet_iac_)
      {
        bridge->telnet_iac_ = false;
        if (byte == 0xFF)
        {
          bridge->uplink_buffer_[output_len++] = 0xFF;
        }
        else if (byte >= 0xFB && byte <= 0xFE)
        {
          bridge->telnet_skip_ = true;
        }
        continue;
      }
      if (byte == 0xFF)
      {
        bridge->telnet_iac_ = true;
        continue;
      }
      bridge->uplink_buffer_[output_len++] = byte;
    }

    if (output_len != 0U &&
        WriteUart(port, bridge->uplink_buffer_, output_len) != static_cast<int>(output_len))
    {
      break;
    }
  }

  bridge->session_active_.store(false);
  shutdown(bridge->session_fd_, SHUT_RDWR);
  xSemaphoreGive(bridge->peer_done_);
  vTaskDeleteWithCaps(nullptr);
}

bool WirelessUartTcpBridge::InitUart()
{
  const auto port = static_cast<uart_port_t>(Config::kWirelessUartPort);
  uart_config_t config = {};
  config.baud_rate = static_cast<int>(Config::kWirelessUartBaud);
  config.data_bits = UART_DATA_8_BITS;
  config.parity = UART_PARITY_DISABLE;
  config.stop_bits = UART_STOP_BITS_1;
  config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  config.source_clk = UART_SCLK_DEFAULT;

  uart_events_ = xQueueCreate(kEventQueueSize, sizeof(uart_event_t));
  peer_done_ = xSemaphoreCreateBinary();
  if (uart_events_ == nullptr || peer_done_ == nullptr)
  {
    return false;
  }

  esp_err_t err =
      uart_driver_install(port, kRxBufferSize, kTxBufferSize, kEventQueueSize, &uart_events_, 0);
  if (err == ESP_OK)
  {
    err = uart_param_config(port, &config);
  }
  if (err == ESP_OK)
  {
    err = uart_set_pin(port, Config::kWirelessUartTxGpio, Config::kWirelessUartRxGpio,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  }
  if (err == ESP_OK)
  {
    err = gpio_set_pull_mode(static_cast<gpio_num_t>(Config::kWirelessUartRxGpio),
                             GPIO_PULLUP_ONLY);
  }
  if (err != ESP_OK)
  {
    ESP_LOGE(kTag, "UART%d configuration failed: %s", Config::kWirelessUartPort,
             esp_err_to_name(err));
    return false;
  }

  uint32_t actual_baud = 0;
  (void)uart_get_baudrate(port, &actual_baud);
  ESP_LOGI(kTag, "ready: UART%d TX=GPIO%d RX=GPIO%d, %lu->%lu bps, TCP=%u",
           Config::kWirelessUartPort, Config::kWirelessUartTxGpio,
           Config::kWirelessUartRxGpio, static_cast<unsigned long>(Config::kWirelessUartBaud),
           static_cast<unsigned long>(actual_baud), Config::kWirelessUartTcpPort);
  return true;
}

int WirelessUartTcpBridge::Listen() const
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
  address.sin_port = htons(Config::kWirelessUartTcpPort);
  if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(fd, 2) != 0)
  {
    close(fd);
    return -1;
  }
  return fd;
}

bool WirelessUartTcpBridge::ConfigureSocket(int fd)
{
  int one = 1;
  if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0)
  {
    return false;
  }

  const int keep_idle = 10;
  const int keep_interval = 5;
  const int keep_count = 3;
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &keep_idle, sizeof(keep_idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &keep_interval, sizeof(keep_interval));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &keep_count, sizeof(keep_count));

  const timeval send_timeout{3, 0};
  return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) == 0;
}

bool WirelessUartTcpBridge::SendAll(int fd, const uint8_t* data, size_t len)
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

int WirelessUartTcpBridge::WriteUart(uart_port_t port, const uint8_t* data, size_t len)
{
  size_t written = 0;
  while (written < len)
  {
    const size_t chunk = (len - written > kUartWriteChunk) ? kUartWriteChunk : len - written;
    const int result = uart_write_bytes(port, reinterpret_cast<const char*>(data + written), chunk);
    if (result <= 0)
    {
      break;
    }
    written += static_cast<size_t>(result);
    if (written < len)
    {
      vTaskDelay(pdMS_TO_TICKS(kUartWriteGapMs));
    }
  }
  return static_cast<int>(written);
}

void WirelessUartTcpBridge::LogUartEvents()
{
  uart_event_t event = {};
  while (xQueueReceive(uart_events_, &event, 0) == pdTRUE)
  {
    if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
        event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR)
    {
      ESP_LOGW(kTag, "UART event %d size=%d; check baud rate, wiring and ground",
               static_cast<int>(event.type), event.size);
    }
  }
}

void WirelessUartTcpBridge::RunSession(int fd)
{
  session_fd_ = fd;
  session_active_.store(true);
  telnet_iac_ = false;
  telnet_skip_ = false;
  uart_flush_input(static_cast<uart_port_t>(Config::kWirelessUartPort));
  (void)xSemaphoreTake(peer_done_, 0);

  if (xTaskCreatePinnedToCoreWithCaps(
          &WirelessUartTcpBridge::UplinkTaskEntry, "wireless_uart_rx", kUplinkStack, this,
          kUplinkPriority, nullptr, core_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
  {
    ESP_LOGE(kTag, "TCP->UART task creation failed");
    session_active_.store(false);
    return;
  }

  ESP_LOGI(kTag, "TCP client connected: 192.168.4.1:%u", Config::kWirelessUartTcpPort);
  while (session_active_.load())
  {
    const int received =
        uart_read_bytes(static_cast<uart_port_t>(Config::kWirelessUartPort),
                        downlink_buffer_, sizeof(downlink_buffer_), pdMS_TO_TICKS(kReadTimeoutMs));
    LogUartEvents();
    if (received > 0 && !SendAll(fd, downlink_buffer_, static_cast<size_t>(received)))
    {
      break;
    }
  }

  session_active_.store(false);
  shutdown(fd, SHUT_RDWR);
  (void)xSemaphoreTake(peer_done_, pdMS_TO_TICKS(1000));
  ESP_LOGI(kTag, "TCP client disconnected");
}

void WirelessUartTcpBridge::Run()
{
  if (!InitUart())
  {
    vTaskDeleteWithCaps(nullptr);
    return;
  }

  const int listen_fd = Listen();
  if (listen_fd < 0)
  {
    ESP_LOGE(kTag, "TCP listen on port %u failed: errno=%d", Config::kWirelessUartTcpPort,
             errno);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  ESP_LOGI(kTag, "wireless console UART ready: nc 192.168.4.1 %u",
           Config::kWirelessUartTcpPort);

  for (;;)
  {
    const int fd = accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
    {
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    if (!ConfigureSocket(fd))
    {
      close(fd);
      continue;
    }
    RunSession(fd);
    close(fd);
    session_fd_ = -1;
  }
}

}  // namespace XrDap
