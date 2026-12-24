// SPDX-License-Identifier: Apache-2.0
#pragma once

// X1 原 UART1 控制台改接 UART2，使用 TCP 3335。
//
// 数据保持透明：不解析命令、不回显、不插入欢迎文字。同一时间只服务一个 TCP
// 客户端。TCP 客户端发来的 Telnet IAC 协商字节会被过滤，真数据原样写到 UART。

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

namespace XrDap
{

class WirelessUartTcpBridge
{
 public:
  bool Start(int core);

 private:
  static void ServerTaskEntry(void* arg);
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
  bool telnet_iac_ = false;
  bool telnet_skip_ = false;
  alignas(64) uint8_t downlink_buffer_[4096] = {};
  alignas(64) uint8_t uplink_buffer_[4096] = {};
};

}  // namespace XrDap
