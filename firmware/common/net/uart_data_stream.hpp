// SPDX-License-Identifier: Apache-2.0
#pragma once

// X1 UART1 原始双向数据通道：UART1 <-> TCP 23。
// 与 UART2 控制台独立；不解析协议，也不经过 USB Host。
//
// X1 raw bidirectional data channel: UART1 <-> TCP 23.
// It is independent from the UART2 console, does not parse the data, and does not use
// USB Host.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

namespace XrDap
{

struct UartDataStatus
{
  bool started;
  bool ready;
  bool client_connected;
  uint32_t uart_rx_bytes;
  uint32_t tcp_rx_bytes;
  uint32_t uart_tx_bytes;
  uint32_t tcp_tx_bytes;
  uint32_t uart_error_events;
};

/// 读取当前 UART1 数据桥状态 / Read the current UART1 data bridge state.
UartDataStatus GetUartDataStatus();

/// UART1 数据通道（TCP 23）。
class UartDataStream
{
 public:
  /// @brief 安装 UART1 驱动并启动 TCP 服务。
  /// @param core UART 和网络任务所在的核。
  bool Start(int core);

 private:
  static void TaskEntry(void* arg);
  static void UplinkTaskEntry(void* arg);

  void Run();
  void RunSession(int fd);
  bool InitUart();
  int Listen() const;
  static bool ConfigureSocket(int fd);
  static bool SendAll(int fd, const uint8_t* data, size_t len);
  static int WriteUart(uart_port_t port, const uint8_t* data, size_t len);
  void LogUartEvents();

  QueueHandle_t uart_events_ = nullptr;
  SemaphoreHandle_t peer_done_ = nullptr;
  int session_fd_ = -1;
  std::atomic<bool> session_active_{false};
  int core_ = 0;
  bool started_ = false;
  uint32_t last_error_log_ms_ = 0;
  uint8_t* downlink_buffer_ = nullptr;
  uint8_t* uplink_buffer_ = nullptr;
};

}  // namespace XrDap
