// SPDX-License-Identifier: Apache-2.0
#include "uart_data_stream.hpp"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>

#include "config.hpp"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "uart_data";
constexpr size_t kRxBufferSize = 4096;
constexpr size_t kTxBufferSize = 2048;
constexpr int kEventQueueSize = 16;
constexpr size_t kIoBufferSize = 8192;
constexpr uint32_t kReadTimeoutMs = 10;
constexpr uint32_t kBatchDelayMs = 2;
constexpr uint32_t kServerStack = 8192;
constexpr uint32_t kUplinkStack = 8192;
constexpr unsigned kServerPriority = 8;
constexpr unsigned kUplinkPriority = 8;
constexpr size_t kUartWriteChunk = 2048;

std::atomic<bool> s_started{false};
std::atomic<bool> s_ready{false};
std::atomic<bool> s_client_connected{false};
std::atomic<uint32_t> s_uart_rx_bytes{0};
std::atomic<uint32_t> s_tcp_rx_bytes{0};
std::atomic<uint32_t> s_uart_tx_bytes{0};
std::atomic<uint32_t> s_tcp_tx_bytes{0};
std::atomic<uint32_t> s_uart_error_events{0};

uint8_t* AllocateIoBuffer()
{
  uint8_t* buffer = static_cast<uint8_t*>(
      heap_caps_malloc(kIoBufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (buffer == nullptr)
  {
    buffer = static_cast<uint8_t*>(
        heap_caps_malloc(kIoBufferSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  return buffer;
}
}  // namespace

UartDataStatus GetUartDataStatus()
{
  return {
      s_started.load(std::memory_order_acquire),
      s_ready.load(std::memory_order_acquire),
      s_client_connected.load(std::memory_order_acquire),
      s_uart_rx_bytes.load(std::memory_order_relaxed),
      s_tcp_rx_bytes.load(std::memory_order_relaxed),
      s_uart_tx_bytes.load(std::memory_order_relaxed),
      s_tcp_tx_bytes.load(std::memory_order_relaxed),
      s_uart_error_events.load(std::memory_order_relaxed),
  };
}

bool UartDataStream::Start(int core)
{
  if (started_)
  {
    return true;
  }
  core_ = core;
  if (xTaskCreatePinnedToCoreWithCaps(
          &UartDataStream::TaskEntry, "uart_data", kServerStack, this, kServerPriority,
          nullptr, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
      xTaskCreatePinnedToCore(&UartDataStream::TaskEntry, "uart_data", kServerStack, this,
                              kServerPriority, nullptr, core) != pdPASS)
  {
    return false;
  }
  started_ = true;
  s_started.store(true, std::memory_order_release);
  return true;
}

void UartDataStream::TaskEntry(void* arg)
{
  static_cast<UartDataStream*>(arg)->Run();
}

void UartDataStream::UplinkTaskEntry(void* arg)
{
  auto* stream = static_cast<UartDataStream*>(arg);
  const auto port = static_cast<uart_port_t>(Config::kUartDataPort);
  while (stream->session_active_.load(std::memory_order_acquire))
  {
    const int received =
        recv(stream->session_fd_, stream->uplink_buffer_, kIoBufferSize, 0);
    if (received <= 0)
    {
      if (received < 0 && errno == EINTR)
      {
        continue;
      }
      break;
    }

    s_tcp_rx_bytes.fetch_add(static_cast<uint32_t>(received), std::memory_order_relaxed);
    const int written = WriteUart(port, stream->uplink_buffer_,
                                  static_cast<size_t>(received));
    if (written > 0)
    {
      s_uart_tx_bytes.fetch_add(static_cast<uint32_t>(written),
                                std::memory_order_relaxed);
    }
    if (written != received)
    {
      break;
    }
  }

  stream->session_active_.store(false, std::memory_order_release);
  shutdown(stream->session_fd_, SHUT_RDWR);
  xSemaphoreGive(stream->peer_done_);
  vTaskDeleteWithCaps(nullptr);
}

bool UartDataStream::InitUart()
{
  const auto port = static_cast<uart_port_t>(Config::kUartDataPort);
  uart_config_t config = {};
  config.baud_rate = static_cast<int>(Config::kUartDataBaud);
  config.data_bits = UART_DATA_8_BITS;
  config.parity = UART_PARITY_DISABLE;
  config.stop_bits = UART_STOP_BITS_1;
  config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  config.source_clk = UART_SCLK_DEFAULT;

  uart_events_ = xQueueCreate(kEventQueueSize, sizeof(uart_event_t));
  peer_done_ = xSemaphoreCreateBinary();
  if (uart_events_ == nullptr || peer_done_ == nullptr)
  {
    ESP_LOGE(kTag, "UART1 synchronization allocation failed");
    return false;
  }

  esp_err_t err =
      uart_driver_install(port, kRxBufferSize, kTxBufferSize, kEventQueueSize,
                          &uart_events_, 0);
  if (err == ESP_OK)
  {
    err = uart_param_config(port, &config);
  }
  if (err == ESP_OK)
  {
    err = uart_set_pin(port, Config::kUartDataTxGpio, Config::kUartDataRxGpio,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  }
  if (err == ESP_OK)
  {
    err = gpio_set_pull_mode(static_cast<gpio_num_t>(Config::kUartDataRxGpio),
                             GPIO_PULLUP_ONLY);
  }
  if (err != ESP_OK)
  {
  ESP_LOGE(kTag, "UART%d configuration failed: %s", Config::kUartDataPort,
             esp_err_to_name(err));
    return false;
  }

  s_ready.store(true, std::memory_order_release);
  uint32_t actual_baud = 0;
  (void)uart_get_baudrate(port, &actual_baud);
  ESP_LOGI(kTag, "ready: UART%d TX=GPIO%d RX=GPIO%d, %lu->%lu bps, TCP=%u",
           Config::kUartDataPort, Config::kUartDataTxGpio, Config::kUartDataRxGpio,
           static_cast<unsigned long>(Config::kUartDataBaud),
           static_cast<unsigned long>(actual_baud), Config::kUartDataTcpPort);
  return true;
}

int UartDataStream::Listen() const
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
  address.sin_port = htons(Config::kUartDataTcpPort);
  if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(fd, 2) != 0)
  {
    close(fd);
    return -1;
  }

  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0)
  {
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
  return fd;
}

bool UartDataStream::ConfigureSocket(int fd)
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

  const timeval send_timeout{5, 0};
  return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) == 0;
}

bool UartDataStream::SendAll(int fd, const uint8_t* data, size_t len)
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

int UartDataStream::WriteUart(uart_port_t port, const uint8_t* data, size_t len)
{
  size_t written = 0;
  while (written < len)
  {
    const size_t chunk =
        (len - written > kUartWriteChunk) ? kUartWriteChunk : len - written;
    const int result =
        uart_write_bytes(port, reinterpret_cast<const char*>(data + written), chunk);
    if (result <= 0)
    {
      break;
    }
    written += static_cast<size_t>(result);
  }
  return static_cast<int>(written);
}

void UartDataStream::LogUartEvents()
{
  uart_event_t event = {};
  uint32_t errors = 0;
  while (xQueueReceive(uart_events_, &event, 0) == pdTRUE)
  {
    if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
        event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR)
    {
      ++errors;
    }
  }
  if (errors == 0U)
  {
    return;
  }

  s_uart_error_events.fetch_add(errors, std::memory_order_relaxed);
  const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
  if (last_error_log_ms_ == 0U || now_ms - last_error_log_ms_ >= 1000U)
  {
    last_error_log_ms_ = now_ms;
    ESP_LOGW(kTag, "UART1 error events=%lu; total=%lu", static_cast<unsigned long>(errors),
             static_cast<unsigned long>(s_uart_error_events.load(std::memory_order_relaxed)));
  }
}

void UartDataStream::RunSession(int fd)
{
  session_fd_ = fd;
  session_active_.store(true, std::memory_order_release);
  const auto port = static_cast<uart_port_t>(Config::kUartDataPort);
  uart_flush_input(port);
  LogUartEvents();
  (void)xSemaphoreTake(peer_done_, 0);
  s_client_connected.store(true, std::memory_order_release);

  if (xTaskCreatePinnedToCoreWithCaps(
          &UartDataStream::UplinkTaskEntry, "uart_data_rx", kUplinkStack, this,
          kUplinkPriority, nullptr, core_,
          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
      xTaskCreatePinnedToCore(&UartDataStream::UplinkTaskEntry, "uart_data_rx",
                              kUplinkStack, this, kUplinkPriority, nullptr, core_) != pdPASS)
  {
    ESP_LOGE(kTag, "TCP->UART1 task creation failed");
    session_active_.store(false, std::memory_order_release);
    s_client_connected.store(false, std::memory_order_release);
    return;
  }

  ESP_LOGI(kTag, "TCP client connected: 192.168.4.1:%u", Config::kUartDataTcpPort);
  while (session_active_.load(std::memory_order_acquire))
  {
    int received =
        uart_read_bytes(port, downlink_buffer_, kIoBufferSize, pdMS_TO_TICKS(kReadTimeoutMs));
    LogUartEvents();
    if (received <= 0)
    {
      continue;
    }

    if (received < static_cast<int>(kIoBufferSize))
    {
      vTaskDelay(pdMS_TO_TICKS(kBatchDelayMs));
      while (received < static_cast<int>(kIoBufferSize))
      {
        const int more =
            uart_read_bytes(port, downlink_buffer_ + received,
                            kIoBufferSize - static_cast<size_t>(received), 0);
        if (more <= 0)
        {
          break;
        }
        received += more;
      }
    }

    s_uart_rx_bytes.fetch_add(static_cast<uint32_t>(received), std::memory_order_relaxed);
    if (!SendAll(fd, downlink_buffer_, static_cast<size_t>(received)))
    {
      break;
    }
    s_tcp_tx_bytes.fetch_add(static_cast<uint32_t>(received), std::memory_order_relaxed);
  }

  session_active_.store(false, std::memory_order_release);
  shutdown(fd, SHUT_RDWR);
  (void)xSemaphoreTake(peer_done_, pdMS_TO_TICKS(1000));
  s_client_connected.store(false, std::memory_order_release);
  ESP_LOGI(kTag, "TCP client disconnected");
}

void UartDataStream::Run()
{
  downlink_buffer_ = AllocateIoBuffer();
  uplink_buffer_ = AllocateIoBuffer();
  if (downlink_buffer_ == nullptr || uplink_buffer_ == nullptr)
  {
    ESP_LOGE(kTag, "UART1 I/O buffer allocation failed");
    heap_caps_free(downlink_buffer_);
    heap_caps_free(uplink_buffer_);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  if (!InitUart())
  {
    heap_caps_free(downlink_buffer_);
    heap_caps_free(uplink_buffer_);
    vTaskDeleteWithCaps(nullptr);
    return;
  }

  const int listen_fd = Listen();
  if (listen_fd < 0)
  {
    ESP_LOGE(kTag, "TCP listen on port %u failed: errno=%d", Config::kUartDataTcpPort,
             errno);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  ESP_LOGI(kTag, "UART1 data ready: TCP %u", Config::kUartDataTcpPort);

  const auto port = static_cast<uart_port_t>(Config::kUartDataPort);
  for (;;)
  {
    const int fd = accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
    {
      if (errno == EAGAIN || errno == EWOULDBLOCK)
      {
        // 没有客户端时持续丢弃 UART1 输入，防止重连后吐出旧数据。
        // Drain UART1 while disconnected so a later client does not receive stale data.
        (void)uart_read_bytes(port, downlink_buffer_, kIoBufferSize,
                              pdMS_TO_TICKS(kReadTimeoutMs));
        LogUartEvents();
        continue;
      }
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
