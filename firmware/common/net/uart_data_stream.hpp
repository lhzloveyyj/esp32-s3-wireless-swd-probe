// SPDX-License-Identifier: Apache-2.0
#pragma once

// X1 UART1 原始双向数据通道：UART1 <-> TCP 3335。
// 与 UART2 控制台独立；不解析协议，也不经过 USB Host。
//
// X1 raw bidirectional data channel: UART1 <-> TCP 3335.
// It is independent from the UART2 console, does not parse the data, and does not use
// USB Host.
//
// 同时开放 TCP 3336，连接时临时复用 UART1 执行 N32 OTA。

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
  /// @brief 安装 UART1 驱动，启动 TCP 3335 数据服务和 TCP 3336 N32 OTA 服务。
  /// @param core UART 和网络任务所在的核。
  bool Start(int core);

 private:
  static void TaskEntry(void* arg);
  static void UplinkTaskEntry(void* arg);
  /// 独立监听 3336，不复制 OTA 解析器；收到连接后与 3335 互斥占用 UART1。
  static void OtaServerTaskEntry(void* arg);

  /// 数据端口 3335 的 accept/下发循环。
  void Run();
  /// N32 OTA 端口 3336 的 accept/互斥接管循环。
  void RunOta();
  /// 第二阶段满 30 秒仍未收到遥测时，按固定时长进入完成页。
  void FinishTimedOtaInstall();
  /// @param data_channel true=3335 数据会话，false=3336 N32 OTA 会话。
  void RunSession(int fd, bool data_channel);
  /// 监听指定端口，3335 和 3336 复用同一套 socket 建立逻辑。
  int Listen(uint16_t tcp_port) const;
  bool InitUart();
  static bool ConfigureSocket(int fd);
  static bool SendAll(int fd, const uint8_t* data, size_t len);
  static int WriteUart(uart_port_t port, const uint8_t* data, size_t len);
  void LogUartEvents();

  QueueHandle_t uart_events_ = nullptr;
  SemaphoreHandle_t peer_done_ = nullptr;
  /*
   * 以下状态共同维护“同一时刻只有一个 TCP 会话拥有 UART1”的不变量：
   *   uart_lock_      - 串行化两个端口的 RunSession，避免 UART 半双工操作并发；
   *   data_fd_        - 正在服务的 data socket，OTA 接入时 shutdown() 唤醒它；
   *   ota_active_     - 3336 会话已接管 UART1，3335 暂停 accept 和空载 drain；
   *   ota_ui_started_ - 是否已为本次传输创建本地 N32 更新状态；
   *   ota_rx_bytes_   - 本次 3336 已转发给 UART1 的 TCP 字节数，用于本地动画。
   *   ota_install_pending_ - 下载已结束，等待 N32 重启后的遥测确认第二阶段完成。
   */
  SemaphoreHandle_t uart_lock_ = nullptr;
  std::atomic<int> data_fd_{-1};
  std::atomic<bool> ota_active_{false};
  std::atomic<bool> ota_ui_started_{false};
  std::atomic<uint32_t> ota_rx_bytes_{0};
  std::atomic<bool> ota_install_pending_{false};
  uint32_t ota_install_started_ms_ = 0;
  int session_fd_ = -1;
  std::atomic<bool> session_active_{false};
  int core_ = 0;
  bool started_ = false;
  uint32_t last_error_log_ms_ = 0;
  uint8_t* downlink_buffer_ = nullptr;
  uint8_t* uplink_buffer_ = nullptr;
};

}  // namespace XrDap
