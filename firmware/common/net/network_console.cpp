// SPDX-License-Identifier: Apache-2.0
#include "network_console.hpp"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "config.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "heap_report.hpp"
#include "lwip/sockets.h"
#include "probe_info.hpp"
#include "uart_data_stream.hpp"
#include "wifi_settings.hpp"

namespace XrDap
{
namespace
{
constexpr char kTag[] = "net_console";
constexpr size_t kLineMax = 159;
constexpr uint32_t kStackSize = 8192;
constexpr unsigned kPriority = 6;

bool EqualsIgnoreCase(const char* a, const char* b)
{
  while (*a != 0 && *b != 0)
  {
    if (std::tolower(static_cast<unsigned char>(*a)) !=
        std::tolower(static_cast<unsigned char>(*b)))
    {
      return false;
    }
    ++a;
    ++b;
  }
  return *a == 0 && *b == 0;
}

char* Trim(char* text)
{
  while (*text == ' ' || *text == '\t')
  {
    ++text;
  }
  char* end = text + std::strlen(text);
  while (end > text && (end[-1] == ' ' || end[-1] == '\t'))
  {
    *--end = 0;
  }
  return text;
}

bool NextToken(char*& text, char*& token)
{
  while (*text == ' ' || *text == '\t')
  {
    ++text;
  }
  if (*text == 0)
  {
    return false;
  }
  if (*text == '"')
  {
    token = ++text;
    while (*text != 0 && *text != '"')
    {
      ++text;
    }
  }
  else
  {
    token = text;
    while (*text != 0 && *text != ' ' && *text != '\t')
    {
      ++text;
    }
  }
  if (*text != 0)
  {
    *text++ = 0;
  }
  return true;
}

}  // namespace

NetworkConsole::NetworkConsole(WifiSettings& settings, HeapReport* heap)
    : settings_(settings), heap_(heap)
{
}

bool NetworkConsole::Start(int core)
{
  if (started_)
  {
    return true;
  }
  started_ = true;
  if (xTaskCreatePinnedToCoreWithCaps(
          &NetworkConsole::TaskEntry, "net_console", kStackSize, this, kPriority, nullptr,
          core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
  {
    return true;
  }
  ESP_LOGW(kTag, "PSRAM task allocation failed, retrying in internal RAM");
  return xTaskCreatePinnedToCore(&NetworkConsole::TaskEntry, "net_console", kStackSize,
                                 this, kPriority, nullptr, core) == pdPASS;
}

void NetworkConsole::TaskEntry(void* arg)
{
  static_cast<NetworkConsole*>(arg)->Run();
}

bool NetworkConsole::SendAll(int fd, const char* text, size_t len)
{
  if (len == 0U)
  {
    len = std::strlen(text);
  }
  const uint8_t* data = reinterpret_cast<const uint8_t*>(text);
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

void NetworkConsole::HeapWrite(void* ctx, const char* text, size_t len)
{
  const int fd = *static_cast<int*>(ctx);
  (void)SendAll(fd, text, len);
}

void NetworkConsole::PrintPrompt(int fd)
{
  (void)SendAll(fd, "\r\nesp> ");
}

void NetworkConsole::PrintHelp(int fd)
{
  (void)SendAll(fd,
                "命令:\r\n"
                "  help                      显示命令\r\n"
                "  status                    ESP、Wi-Fi、堆和运行时间\r\n"
                "  data                      UART1 数据通道状态\r\n"
                "  mem                       内部 SRAM 与 PSRAM\r\n"
                "  tcp                       列出 TCP 端口\r\n"
                "  heap                      堆和各任务栈剩余量\r\n"
                "  wifi status               查看 Wi-Fi 状态\r\n"
                "  wifi set <热点> [<密码>]  保存热点参数\r\n"
                "  wifi clear                清除热点参数\r\n"
                "  clear                     清屏\r\n"
                "  exit                      断开当前终端\r\n");
}

void NetworkConsole::PrintStatus(int fd)
{
  char text[320];
  const int64_t uptime_s = esp_timer_get_time() / 1000000;
  std::snprintf(
      text, sizeof(text),
      "ESP 无线终端\r\n"
      "热点: %s\r\n"
      "地址: 192.168.4.1\r\n"
      "运行时间: %lld s\r\n"
      "内部堆: free=%u, minimum=%u, largest=%u\r\n"
      "PSRAM: free=%u\r\n",
      ProbeAccessPointSsid(), static_cast<long long>(uptime_s),
      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(
          heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(
          heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  (void)SendAll(fd, text);
}

void NetworkConsole::PrintData(int fd)
{
  const UartDataStatus status = GetUartDataStatus();
  char text[640];
  std::snprintf(
      text, sizeof(text),
      "UART1 data bridge: %s\r\n"
      "UART1: TX=GPIO%d RX=GPIO%d @ %u bps\r\n"
      "TCP: %u\r\n"
      "Client: %s\r\n"
      "UART1 -> TCP bytes: rx=%lu tx=%lu\r\n"
      "TCP -> UART1 bytes: rx=%lu tx=%lu\r\n"
      "UART1 error events: %lu\r\n",
      !status.started ? "stopped" : (status.ready ? "ready" : "starting"),
      Config::kUartDataTxGpio, Config::kUartDataRxGpio,
      static_cast<unsigned>(Config::kUartDataBaud), Config::kUartDataTcpPort,
      status.client_connected ? "connected" : "disconnected",
      static_cast<unsigned long>(status.uart_rx_bytes),
      static_cast<unsigned long>(status.tcp_tx_bytes),
      static_cast<unsigned long>(status.tcp_rx_bytes),
      static_cast<unsigned long>(status.uart_tx_bytes),
      static_cast<unsigned long>(status.uart_error_events));
  (void)SendAll(fd, text);
}

void NetworkConsole::PrintMemory(int fd)
{
  char text[384];
  std::snprintf(
      text, sizeof(text),
      "Internal SRAM: total=%u free=%u largest=%u minimum=%u\r\n"
      "PSRAM:         total=%u free=%u largest=%u minimum=%u\r\n",
      static_cast<unsigned>(heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(
          heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(
          heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(
          heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
      static_cast<unsigned>(
          heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  (void)SendAll(fd, text);
}

void NetworkConsole::PrintTcpPorts(int fd)
{
  char text[320];
  std::snprintf(text, sizeof(text),
                "TCP ports:\r\n"
                "  %u  UART1 raw data\r\n"
                "  %u  UART2 transparent console\r\n"
                "  %u  ESP wireless console\r\n"
                "  %u  CMSIS-DAP over TCP\r\n",
                Config::kUartDataTcpPort, Config::kWirelessUartTcpPort,
                Config::kNetworkConsoleTcpPort, Config::kTcpPort);
  (void)SendAll(fd, text);
}

bool NetworkConsole::HandleCommand(int fd, char* line)
{
  line = Trim(line);
  if (*line == 0)
  {
    return true;
  }
  if (EqualsIgnoreCase(line, "help") || EqualsIgnoreCase(line, "?"))
  {
    PrintHelp(fd);
    return true;
  }
  if (EqualsIgnoreCase(line, "status"))
  {
    PrintStatus(fd);
    return true;
  }
  if (EqualsIgnoreCase(line, "data") || EqualsIgnoreCase(line, "uart2"))
  {
    PrintData(fd);
    return true;
  }
  if (EqualsIgnoreCase(line, "mem") || EqualsIgnoreCase(line, "free"))
  {
    PrintMemory(fd);
    return true;
  }
  if (EqualsIgnoreCase(line, "tcp") || EqualsIgnoreCase(line, "ports"))
  {
    PrintTcpPorts(fd);
    return true;
  }
  if (EqualsIgnoreCase(line, "heap") && heap_ != nullptr)
  {
    int output_fd = fd;
    heap_->Write(&NetworkConsole::HeapWrite, &output_fd);
    return true;
  }
  if (EqualsIgnoreCase(line, "clear"))
  {
    (void)SendAll(fd, "\033[2J\033[H");
    return true;
  }
  if (EqualsIgnoreCase(line, "exit") || EqualsIgnoreCase(line, "quit"))
  {
    (void)SendAll(fd, "bye\r\n");
    return false;
  }

  char* command = line;
  char* args = line;
  while (*args != 0 && *args != ' ')
  {
    ++args;
  }
  if (*args != 0)
  {
    *args++ = 0;
  }
  while (*args == ' ')
  {
    ++args;
  }
  if (!EqualsIgnoreCase(command, "wifi"))
  {
    (void)SendAll(fd, "未知命令，输入 help 查看命令\r\n");
    return true;
  }

  char* subcommand = nullptr;
  if (!NextToken(args, subcommand))
  {
    (void)SendAll(fd, "用法：wifi <status|set|clear>\r\n");
    return true;
  }
  if (EqualsIgnoreCase(subcommand, "status"))
  {
    const WifiStatus status = settings_.Status();
    char response[192];
    const char* ssid = status.ssid[0] != 0 ? status.ssid : ProbeAccessPointSsid();
    std::snprintf(response, sizeof(response), "Wi-Fi 状态: %s, SSID=%s, RSSI=%d dBm\r\n",
                  status.connected ? "已连接" : "未连接", ssid, status.rssi);
    (void)SendAll(fd, response);
    return true;
  }
  if (EqualsIgnoreCase(subcommand, "clear"))
  {
    if (settings_.Clear(EraseSource::CONSOLE))
    {
      (void)SendAll(fd, "热点参数已清除，设备将重启\r\n");
      settings_.RestartLater();
    }
    else
    {
      (void)SendAll(fd, "清除失败\r\n");
    }
    return true;
  }
  if (EqualsIgnoreCase(subcommand, "set"))
  {
    char* ssid = nullptr;
    char* password = nullptr;
    if (!NextToken(args, ssid))
    {
      (void)SendAll(fd, "用法：wifi set <热点> [<密码>]\r\n");
      return true;
    }
    if (!NextToken(args, password))
    {
      password = const_cast<char*>("");
    }
    const WifiSettings::SaveResult result = settings_.Save(ssid, password);
    if (result == WifiSettings::SaveResult::INVALID)
    {
      (void)SendAll(fd,
                    "热点名要 1 到 32 个字节，密码要 8 到 63 个字节（或不填）\r\n");
      return true;
    }
    if (result != WifiSettings::SaveResult::OK)
    {
      (void)SendAll(fd, "保存失败\r\n");
      return true;
    }
    (void)SendAll(fd, "已保存，设备将重启\r\n");
    settings_.RestartLater();
    return true;
  }

  (void)SendAll(fd, "未知 wifi 命令\r\n");
  return true;
}

void NetworkConsole::ServeClient(int listen_fd, int fd)
{
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  const int keep_idle = 5;
  const int keep_interval = 2;
  const int keep_count = 3;
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &keep_idle, sizeof(keep_idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &keep_interval, sizeof(keep_interval));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &keep_count, sizeof(keep_count));
  const timeval timeout{2, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

  char line[kLineMax + 1] = {};
  size_t line_len = 0;
  bool last_cr = false;
  uint8_t input[128];

  const auto beginSession = [&]()
  {
    input_fd_ = fd;
    line_len = 0;
    last_cr = false;
    (void)SendAll(fd,
                  "\r\nESP32-S3 无线命令行\r\n"
                  "输入 help 查看命令，输入 exit 断开。\r\n");
    PrintPrompt(fd);
  };
  beginSession();

  while (true)
  {
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(listen_fd, &read_set);
    FD_SET(fd, &read_set);
    timeval wait{1, 0};
    const int ready =
        select((listen_fd > fd ? listen_fd : fd) + 1, &read_set, nullptr, nullptr, &wait);
    if (ready < 0)
    {
      if (errno == EINTR)
      {
        continue;
      }
      break;
    }
    if (ready == 0)
    {
      continue;
    }

    if (FD_ISSET(listen_fd, &read_set))
    {
      const int next_fd = accept(listen_fd, nullptr, nullptr);
      if (next_fd >= 0)
      {
        (void)SendAll(fd, "\r\n新的控制台连接已替换当前会话。\r\n");
        shutdown(fd, SHUT_RDWR);
        close(fd);
        fd = next_fd;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &keep_idle, sizeof(keep_idle));
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &keep_interval,
                   sizeof(keep_interval));
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &keep_count, sizeof(keep_count));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        beginSession();
        continue;
      }
    }

    if (!FD_ISSET(fd, &read_set))
    {
      continue;
    }

    const int received = recv(fd, input, sizeof(input), 0);
    if (received <= 0)
    {
      break;
    }
    for (int i = 0; i < received; ++i)
    {
      const uint8_t byte = input[i];
      if (byte == '\n' && last_cr)
      {
        last_cr = false;
        continue;
      }
      last_cr = byte == '\r';
      if (byte == '\r' || byte == '\n')
      {
        (void)SendAll(fd, "\r\n");
        line[line_len] = 0;
        const bool keep_open = HandleCommand(fd, line);
        line_len = 0;
        if (!keep_open)
        {
          input_fd_ = -1;
          shutdown(fd, SHUT_RDWR);
          close(fd);
          return;
        }
        PrintPrompt(fd);
      }
      else if (byte == 0x08 || byte == 0x7F)
      {
        if (line_len != 0U)
        {
          --line_len;
          (void)SendAll(fd, "\b \b");
        }
      }
      else if (byte >= 0x20 && byte < 0x7F && line_len < kLineMax)
      {
        line[line_len++] = static_cast<char>(byte);
        (void)SendAll(fd, reinterpret_cast<const char*>(&byte), 1);
      }
    }
  }
  input_fd_ = -1;
  shutdown(fd, SHUT_RDWR);
  close(fd);
}

void NetworkConsole::Run()
{
  const int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (listen_fd < 0)
  {
    ESP_LOGE(kTag, "socket failed: errno=%d", errno);
    vTaskDelete(nullptr);
    return;
  }
  int one = 1;
  setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(Config::kNetworkConsoleTcpPort);
  if (bind(listen_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(listen_fd, 2) != 0)
  {
    ESP_LOGE(kTag, "listen %u failed: errno=%d", Config::kNetworkConsoleTcpPort, errno);
    close(listen_fd);
    vTaskDelete(nullptr);
    return;
  }

  for (;;)
  {
    const int fd = accept(listen_fd, nullptr, nullptr);
    if (fd < 0)
    {
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    ServeClient(listen_fd, fd);
  }
}

}  // namespace XrDap
