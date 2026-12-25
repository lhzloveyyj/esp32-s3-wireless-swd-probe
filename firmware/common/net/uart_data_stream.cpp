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
#include "n32_update_status.hpp"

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
/*
 * 3336 转发的是上位机已经编码好的 N32 OTA 字节，DAP 不解析固件长度字段。
 * 当前 .crx 解包后的应用镜像固定为 384 KiB，因此这里用同一大小计算本地进度；
 * 这只是体验层估算，真正的完整性和重启确认仍由 n32_ota_tcp.py 完成。
 */
constexpr uint32_t kN32OtaImageBytes = 393216;
/*
 * 连接刚建立时会先发少量 TEST/能力查询帧，收到前 128 B 不代表刷写已经开始。
 * 用一个小阈值过滤探测流量，避免短暂弹出更新动画。
 */
constexpr uint32_t kOtaUiStartBytes = 128;
/*
 * 与旧版 USB OTA 保持相同预期：固件写入 N32 download 分区后，N32 还要校验
 * 并重启，由启动流程把新固件搬运到应用区。界面在这一阶段固定按 30 秒推进；
 * 若 N32 重启后的遥测提前到达，则提前结束第二阶段。
 */
constexpr uint32_t kN32OtaInstallEstimateMs = 30000;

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
  /*
   * 数据口 3335 与 OTA 口 3336 共用 UART1，互斥锁必须在两个接收任务启动前创建。
   * 任何一方会话退出都会释放锁，另一方才能开始读写，避免 ACK 与遥测交叉。
   */
  uart_lock_ = xSemaphoreCreateMutex();
  if (uart_lock_ == nullptr)
  {
    return false;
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

void UartDataStream::OtaServerTaskEntry(void* arg)
{
  static_cast<UartDataStream*>(arg)->RunOta();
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
    /*
     * 第二阶段只等待 N32 重启后的遥测，不应把上位机重新连上 3336 当作完成。
     * 若用户放弃等待并重新开始一次传输，第一段 TCP 数据会清掉旧的 pending 状态，
     * 防止上一轮安装标记误结束新的下载动画。
     */
    if (stream->ota_install_pending_.load(std::memory_order_acquire))
    {
      stream->ota_install_pending_.store(false, std::memory_order_release);
    }
    /*
     * 本地 UI 状态只观察“TCP 字节是否真的转发给 UART1”，不依赖 PC 额外发送的
     * UDP 报告，因此上位机旧版本也能显示 N32 烧录切页。
     *
     * kUsbOta 是现有 N32 更新动画使用的模式名；这里是 DAP UART1 OTA，仅复用
     * 同一套 UI 状态和页面，不会改变实际传输通道。percent 按固定镜像大小近似
     * 计算，并在 99% 封顶，最终 100% 由会话结束后的 Finish() 产生。
     */
    if (stream->ota_active_.load(std::memory_order_acquire))
    {
      const uint32_t total = stream->ota_rx_bytes_.fetch_add(
                                 static_cast<uint32_t>(received),
                                 std::memory_order_relaxed) +
                             static_cast<uint32_t>(received);
      if (!stream->ota_ui_started_.load(std::memory_order_acquire) &&
          total >= kOtaUiStartBytes)
      {
        stream->ota_ui_started_.store(true, std::memory_order_release);
        N32UpdateStatus::Begin(UpdateMode::kUsbOta, UpdatePhase::kPreparing,
                               kN32OtaImageBytes);
      }
      if (stream->ota_ui_started_.load(std::memory_order_acquire))
      {
        const uint8_t percent = static_cast<uint8_t>(
            total >= kN32OtaImageBytes
                ? 99U
                : static_cast<uint32_t>(total) * 100U / kN32OtaImageBytes);
        N32UpdateStatus::Set(UpdatePhase::kProgramming, percent, total,
                             kN32OtaImageBytes);
      }
    }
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

/*
 * 两个固定 TCP 端口复用同一监听实现。监听 socket 设为非阻塞，使 Run()/RunOta()
 * 在暂时没有客户端时仍能处理 UART 空载 drain 或端口互斥状态。
 */
int UartDataStream::Listen(uint16_t tcp_port) const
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
  address.sin_port = htons(tcp_port);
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

/*
 * 一个真实 TCP 客户端会话的共用主体。
 *
 * data_channel=true 时由 3335 数据口调用，更新全局 s_client_connected 并转发
 * 原始遥测；data_channel=false 时由 3336 调用，不覆盖“数据客户端在线”标志。
 * 两种会话同样启动一个 TCP->UART 接收任务，并通过 session_active_/peer_done_
 * 协作：任一侧断开都会关闭 socket、通知对端任务退出，最终释放外层 uart_lock_。
 */
void UartDataStream::RunSession(int fd, bool data_channel)
{
  session_fd_ = fd;
  session_active_.store(true, std::memory_order_release);
  const auto port = static_cast<uart_port_t>(Config::kUartDataPort);
  uart_flush_input(port);
  LogUartEvents();
  (void)xSemaphoreTake(peer_done_, 0);
  if (data_channel)
  {
    s_client_connected.store(true, std::memory_order_release);
  }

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

  ESP_LOGI(kTag,
           "%s client connected: 192.168.4.1:%u",
           data_channel ? "data" : "N32 OTA",
           data_channel ? Config::kUartDataTcpPort : Config::kUartOtaTcpPort);
  while (session_active_.load(std::memory_order_acquire))
  {
    int received =
        uart_read_bytes(port, downlink_buffer_, kIoBufferSize, pdMS_TO_TICKS(kReadTimeoutMs));
    LogUartEvents();
    /*
     * 第二阶段可能正在等待上位机重新连接 3336 接收 N32 重启遥测。即使当前没有
     * 收到下行数据，也要每 10 ms 检查是否已经达到固定 30 秒期限。
     */
    FinishTimedOtaInstall();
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
    /*
     * N32 下载阶段不会在重连后主动发送 LwPKT；只有校验完成并重启后，UART4 才恢复
     * 正常遥测。因此第二阶段 pending 时收到 UART 下行数据，就按旧版 USB OTA 的
     * TEST 确认含义结束安装界面。
     */
    if (!data_channel &&
        ota_install_pending_.exchange(false, std::memory_order_acq_rel))
    {
      N32UpdateStatus::Finish(true);
      ESP_LOGI(kTag, "N32 reboot telemetry received; OTA install complete");
    }
    if (!SendAll(fd, downlink_buffer_, static_cast<size_t>(received)))
    {
      break;
    }
    s_tcp_tx_bytes.fetch_add(static_cast<uint32_t>(received), std::memory_order_relaxed);
  }

  session_active_.store(false, std::memory_order_release);
  shutdown(fd, SHUT_RDWR);
  (void)xSemaphoreTake(peer_done_, pdMS_TO_TICKS(1000));
  /*
   * 旧版 USB OTA 在最后一个写 ACK 后进入第二阶段，并通过 BeginInstall() 生成
   * “N32 INSTALL”进度。X1 的 UART4 路径不复制 SLIP 解析器，因此以本次成功转发的
   * TCP 字节量判断第一段是否结束：
   *   - 达到当前 384 KiB 镜像：进入第二阶段“搬运/安装”，固定按 30 秒推进；
   *   - 未达到：立即标记失败，避免网络中断后仍显示正在升级。
   * 第二阶段优先由 N32 重启遥测提前确认；30 秒内没有遥测时，由
   * FinishTimedOtaInstall() 按固定时长进入持续显示的完成页。
   */
  if (!data_channel && ota_ui_started_.exchange(false, std::memory_order_acq_rel))
  {
    const uint32_t done = ota_rx_bytes_.load(std::memory_order_relaxed);
    const bool success = done >= kN32OtaImageBytes;
    if (success)
    {
      ota_install_started_ms_ =
          static_cast<uint32_t>(esp_timer_get_time() / 1000);
      ota_install_pending_.store(true, std::memory_order_release);
      N32UpdateStatus::BeginInstall(kN32OtaInstallEstimateMs);
    }
    else
    {
      ota_install_pending_.store(false, std::memory_order_release);
      N32UpdateStatus::Finish(false);
    }
  }
  if (data_channel)
  {
    s_client_connected.store(false, std::memory_order_release);
  }
  ESP_LOGI(kTag, "%s client disconnected", data_channel ? "data" : "N32 OTA");
}

void UartDataStream::FinishTimedOtaInstall()
{
  if (!ota_install_pending_.load(std::memory_order_acquire))
  {
    return;
  }
  const uint32_t now_ms =
      static_cast<uint32_t>(esp_timer_get_time() / 1000);
  if (static_cast<uint32_t>(now_ms - ota_install_started_ms_) <
      kN32OtaInstallEstimateMs)
  {
    return;
  }
  if (ota_install_pending_.exchange(false, std::memory_order_acq_rel))
  {
    N32UpdateStatus::Finish(true);
    ESP_LOGI(kTag, "N32 OTA install stage reached fixed 30 s deadline");
  }
}

/*
 * TCP 3336 的服务循环。
 *
 * 该任务只在启动时创建一次，并固定监听 3336；它不解析 OTA 协议，也不复制 N32
 * 侧 SLIP 解析器，只把 TCP 字节双向转发给 UART1。这与 N1 的透明 TCP/UART 桥
 * 思路一致，同时适用于 X1 上 UART1 临时复用为 N32 OTA 的场景。
 */
void UartDataStream::RunOta()
{
  const int listen_fd = Listen(Config::kUartOtaTcpPort);
  if (listen_fd < 0)
  {
    ESP_LOGE(kTag, "OTA TCP listen %u failed: errno=%d", Config::kUartOtaTcpPort, errno);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  ESP_LOGI(kTag, "N32 OTA ready over UART%d: TCP %u", Config::kUartDataPort,
           Config::kUartOtaTcpPort);

  for (;;)
  {
    const int fd = accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
    {
      /* 没有重连客户端时，同样推进第二阶段的固定 30 秒完成期限。 */
      FinishTimedOtaInstall();
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    if (!ConfigureSocket(fd))
    {
      close(fd);
      continue;
    }

    /*
     * 接管顺序很关键：
     *   1. 先置 ota_active_，让 3335 主循环停止抢读 UART 和接收新数据客户端；
     *   2. 复位本次 UI 计数；
     *   3. shutdown 当前 data_fd_，唤醒阻塞在 recv() 的 3335 上行任务；
     *   4. 取得 uart_lock_，等待旧数据会话完整退出后再让 OTA 使用 UART1。
     * 这样 3336 不会与原遥测并发写 UART，且无需销毁或重建 UART 驱动。
     */
    ota_active_.store(true, std::memory_order_release);
    ota_ui_started_.store(false, std::memory_order_release);
    ota_rx_bytes_.store(0, std::memory_order_release);
    const int data_fd = data_fd_.exchange(-1, std::memory_order_acq_rel);
    if (data_fd >= 0)
    {
      shutdown(data_fd, SHUT_RDWR);
    }
    xSemaphoreTake(uart_lock_, portMAX_DELAY);
    RunSession(fd, false);
    /* 无论 OTA 成功或异常，都必须释放 UART1 才能恢复 3335 数据服务。 */
    xSemaphoreGive(uart_lock_);
    close(fd);
    session_fd_ = -1;
    ota_active_.store(false, std::memory_order_release);
  }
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

  /*
   * 为 3336 建立独立监听任务，使 OTA 接入可以抢占正在进行的 3335 数据会话。
   * 栈优先分配在 PSRAM；不支持该内存属性的配置回退到内部 RAM，不影响端口功能。
   * 任务只负责 socket 与转发，不额外运行协议线程，符合性能优先且不复制 OTA
   * 解析器的设计。
   */
  if (xTaskCreatePinnedToCoreWithCaps(
          &UartDataStream::OtaServerTaskEntry, "uart_ota", kServerStack, this,
          kServerPriority, nullptr, core_,
          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
      xTaskCreatePinnedToCore(&UartDataStream::OtaServerTaskEntry, "uart_ota", kServerStack,
                              this, kServerPriority, nullptr, core_) != pdPASS)
  {
    ESP_LOGE(kTag, "N32 OTA server task creation failed");
  }

  const int listen_fd = Listen(Config::kUartDataTcpPort);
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
        if (!ota_active_.load(std::memory_order_acquire))
        {
          /*
           * 没有数据客户端时丢弃遥测，避免重连后吐出旧帧。只有 ota_active_ 为
           * false 才允许 drain：OTA 正在收到 UART 下行 ACK 时，这里若继续读取会
           * 把 ACK 抢走，导致 3336 收不到应答。
           */
          (void)uart_read_bytes(port, downlink_buffer_, kIoBufferSize,
                                pdMS_TO_TICKS(kReadTimeoutMs));
          LogUartEvents();
        }
        else
        {
          /* 仅等待一个轮询周期，让出 CPU，同时绝不读取 3336 会话的 UART 数据。 */
          vTaskDelay(pdMS_TO_TICKS(kReadTimeoutMs));
        }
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
    if (ota_active_.load(std::memory_order_acquire))
    {
      /* OTA 已接管时直接拒绝新的数据连接，保留 UART1 专供 3336。 */
      close(fd);
      continue;
    }
    /*
     * accept 与 ota_active_ 检查之间存在抢占窗口：先拿 uart_lock_，拿到后再检查
     * 一次。若此时 3336 已开始，立即归还锁并关闭数据 socket；否则记录 data_fd_，
     * 供 RunOta() 在需要抢占时 shutdown()。
     */
    xSemaphoreTake(uart_lock_, portMAX_DELAY);
    if (ota_active_.load(std::memory_order_acquire))
    {
      xSemaphoreGive(uart_lock_);
      close(fd);
      continue;
    }
    data_fd_.store(fd, std::memory_order_release);
    RunSession(fd, true);
    /* 会话结束后清除抢占句柄，确保下一个数据连接不会关闭已复用的 fd。 */
    (void)data_fd_.exchange(-1, std::memory_order_acq_rel);
    xSemaphoreGive(uart_lock_);
    close(fd);
    session_fd_ = -1;
  }
}

}  // namespace XrDap
