// SPDX-License-Identifier: Apache-2.0
#include "n32_update_status.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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
constexpr char kTag[] = "n32_update";
constexpr uint16_t kStatusPort = 3242;
constexpr uint32_t kReceiverStack = 4096;
constexpr unsigned kReceiverPriority = 4;
constexpr uint32_t kReportTimeoutMs = 15000;
constexpr uint32_t kOtaInstallTimeoutMs = 45000;
constexpr uint32_t kEraseBytesPerSecond = 19000;

std::atomic<bool> s_receiver_started{false};
std::atomic<bool> s_has_status{false};
std::atomic<bool> s_active{false};
std::atomic<bool> s_success{true};
std::atomic<uint32_t> s_generation{0};
std::atomic<UpdateMode> s_mode{UpdateMode::kNone};
std::atomic<UpdatePhase> s_phase{UpdatePhase::kIdle};
std::atomic<uint8_t> s_percent{0};
std::atomic<uint32_t> s_done{0};
std::atomic<uint32_t> s_total{0};
std::atomic<uint32_t> s_last_report_ms{0};
std::atomic<uint32_t> s_phase_start_ms{0};
std::atomic<uint32_t> s_install_start_ms{0};
std::atomic<uint32_t> s_install_expected_ms{0};
std::atomic<bool> s_install_timing{false};

uint32_t NowMs()
{
  return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

uint32_t EstimatedEraseMs(uint32_t total)
{
  if (total == 0U)
  {
    return 21000U;
  }
  const uint32_t seconds =
      (total + kEraseBytesPerSecond - 1U) / kEraseBytesPerSecond;
  return std::max<uint32_t>(1000U, seconds * 1000U);
}

bool TokenToMode(const char* text, UpdateMode& mode)
{
  if (std::strcmp(text, "SWD") == 0)
  {
    mode = UpdateMode::kSwd;
    return true;
  }
  if (std::strcmp(text, "OTA") == 0)
  {
    mode = UpdateMode::kUsbOta;
    return true;
  }
  return false;
}

bool TokenToPhase(const char* text, UpdatePhase& phase)
{
  if (std::strcmp(text, "PREPARE") == 0)
  {
    phase = UpdatePhase::kPreparing;
  }
  else if (std::strcmp(text, "ERASE") == 0)
  {
    phase = UpdatePhase::kErasing;
  }
  else if (std::strcmp(text, "PROGRAM") == 0)
  {
    phase = UpdatePhase::kProgramming;
  }
  else if (std::strcmp(text, "VERIFY") == 0)
  {
    phase = UpdatePhase::kVerifying;
  }
  else if (std::strcmp(text, "REBOOT") == 0)
  {
    phase = UpdatePhase::kRebooting;
  }
  else if (std::strcmp(text, "DONE") == 0)
  {
    phase = UpdatePhase::kComplete;
  }
  else if (std::strcmp(text, "FAIL") == 0)
  {
    phase = UpdatePhase::kFailed;
  }
  else
  {
    return false;
  }
  return true;
}

void HandleReport(char* packet)
{
  char* token = std::strtok(packet, " ");
  if (token == nullptr || std::strcmp(token, "XRFLASH") != 0)
  {
    return;
  }

  token = std::strtok(nullptr, " ");
  UpdateMode mode = UpdateMode::kNone;
  if (token == nullptr || !TokenToMode(token, mode))
  {
    return;
  }
  token = std::strtok(nullptr, " ");
  UpdatePhase phase = UpdatePhase::kIdle;
  if (token == nullptr || !TokenToPhase(token, phase))
  {
    return;
  }

  const char* percent_text = std::strtok(nullptr, " ");
  const char* done_text = std::strtok(nullptr, " ");
  const char* total_text = std::strtok(nullptr, " ");
  const unsigned percent = percent_text != nullptr ? std::strtoul(percent_text, nullptr, 10) : 0U;
  const uint32_t done =
      done_text != nullptr ? static_cast<uint32_t>(std::strtoul(done_text, nullptr, 10)) : 0U;
  const uint32_t total =
      total_text != nullptr ? static_cast<uint32_t>(std::strtoul(total_text, nullptr, 10)) : 0U;

  s_last_report_ms.store(NowMs(), std::memory_order_relaxed);
  if (phase == UpdatePhase::kFailed)
  {
    N32UpdateStatus::Finish(false);
    return;
  }
  if (phase == UpdatePhase::kComplete)
  {
    N32UpdateStatus::Finish(true);
    return;
  }
  if (!s_active.load(std::memory_order_acquire) ||
      s_mode.load(std::memory_order_relaxed) != mode)
  {
    N32UpdateStatus::Begin(mode, phase, total);
  }
  N32UpdateStatus::Set(
      phase, static_cast<uint8_t>(percent > 100U ? 100U : percent), done, total);
}

void ReceiverTask(void*)
{
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
  if (fd < 0)
  {
    ESP_LOGE(kTag, "UDP status socket creation failed: errno=%d", errno);
    vTaskDeleteWithCaps(nullptr);
    return;
  }

  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  const timeval timeout{0, 500000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(kStatusPort);
  if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
  {
    ESP_LOGE(kTag, "UDP status bind %u failed: errno=%d", kStatusPort, errno);
    close(fd);
    vTaskDeleteWithCaps(nullptr);
    return;
  }
  ESP_LOGI(kTag, "N32 update status ready: udp://192.168.4.1:%u", kStatusPort);

  char packet[128];
  for (;;)
  {
    const int received = recvfrom(fd, packet, sizeof(packet) - 1, 0, nullptr, nullptr);
    if (received > 0)
    {
      packet[received] = '\0';
      HandleReport(packet);
      continue;
    }
    if (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
    {
      vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (s_active.load(std::memory_order_acquire) &&
        s_mode.load(std::memory_order_relaxed) == UpdateMode::kSwd &&
        NowMs() - s_last_report_ms.load(std::memory_order_relaxed) > kReportTimeoutMs)
    {
      ESP_LOGW(kTag, "SWD update progress report timed out");
      N32UpdateStatus::Finish(false);
    }
  }
}
}  // namespace

bool N32UpdateStatus::Start(int core)
{
  if (s_receiver_started.exchange(true, std::memory_order_acq_rel))
  {
    return true;
  }
  return xTaskCreatePinnedToCoreWithCaps(
             ReceiverTask, "n32_status", kReceiverStack, nullptr, kReceiverPriority,
             nullptr, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void N32UpdateStatus::Begin(UpdateMode mode, UpdatePhase phase, uint32_t total)
{
  s_generation.fetch_add(1U, std::memory_order_relaxed);
  s_mode.store(mode, std::memory_order_relaxed);
  s_phase.store(phase, std::memory_order_relaxed);
  s_phase_start_ms.store(NowMs(), std::memory_order_relaxed);
  s_percent.store(0U, std::memory_order_relaxed);
  s_done.store(0U, std::memory_order_relaxed);
  s_total.store(total, std::memory_order_relaxed);
  s_success.store(true, std::memory_order_relaxed);
  s_install_timing.store(false, std::memory_order_relaxed);
  s_has_status.store(true, std::memory_order_relaxed);
  s_active.store(true, std::memory_order_release);
}

void N32UpdateStatus::Set(UpdatePhase phase, uint8_t percent, uint32_t done,
                          uint32_t total)
{
  if (s_phase.load(std::memory_order_relaxed) != phase)
  {
    s_phase_start_ms.store(NowMs(), std::memory_order_relaxed);
  }
  s_phase.store(phase, std::memory_order_relaxed);
  s_percent.store(percent, std::memory_order_relaxed);
  s_done.store(done, std::memory_order_relaxed);
  s_total.store(total, std::memory_order_relaxed);
  s_has_status.store(true, std::memory_order_relaxed);
}

void N32UpdateStatus::BeginInstall(uint32_t expected_ms)
{
  s_install_start_ms.store(NowMs(), std::memory_order_relaxed);
  s_install_expected_ms.store(expected_ms, std::memory_order_relaxed);
  s_install_timing.store(expected_ms != 0U, std::memory_order_relaxed);
  s_phase.store(UpdatePhase::kInstalling, std::memory_order_relaxed);
  s_percent.store(0U, std::memory_order_relaxed);
  s_done.store(0U, std::memory_order_relaxed);
  s_total.store(expected_ms, std::memory_order_relaxed);
  s_success.store(true, std::memory_order_relaxed);
  s_has_status.store(true, std::memory_order_relaxed);
  s_active.store(true, std::memory_order_release);
}

void N32UpdateStatus::Tick()
{
  if (!s_active.load(std::memory_order_acquire) ||
      s_phase.load(std::memory_order_relaxed) != UpdatePhase::kInstalling)
  {
    return;
  }
  const uint32_t elapsed =
      NowMs() - s_install_start_ms.load(std::memory_order_relaxed);
  if (elapsed > kOtaInstallTimeoutMs)
  {
    N32UpdateStatus::Finish(false);
  }
}

void N32UpdateStatus::Finish(bool success)
{
  s_install_timing.store(false, std::memory_order_relaxed);
  s_success.store(success, std::memory_order_relaxed);
  s_phase.store(success ? UpdatePhase::kComplete : UpdatePhase::kFailed,
                std::memory_order_relaxed);
  if (success)
  {
    s_percent.store(100U, std::memory_order_relaxed);
    const uint32_t total = s_total.load(std::memory_order_relaxed);
    if (total != 0U)
    {
      s_done.store(total, std::memory_order_relaxed);
    }
  }
  s_has_status.store(true, std::memory_order_relaxed);
  s_active.store(false, std::memory_order_release);
}

N32UpdateSnapshot N32UpdateStatus::Get()
{
  N32UpdateSnapshot snapshot = {
      s_has_status.load(std::memory_order_acquire),
      s_active.load(std::memory_order_acquire),
      s_success.load(std::memory_order_relaxed),
      s_generation.load(std::memory_order_relaxed),
      s_mode.load(std::memory_order_relaxed),
      s_phase.load(std::memory_order_relaxed),
      s_percent.load(std::memory_order_relaxed),
      s_done.load(std::memory_order_relaxed),
      s_total.load(std::memory_order_relaxed),
  };
  if (snapshot.active && snapshot.phase == UpdatePhase::kInstalling &&
      s_install_timing.load(std::memory_order_relaxed))
  {
    const uint32_t elapsed =
        NowMs() - s_install_start_ms.load(std::memory_order_relaxed);
    const uint32_t expected =
        s_install_expected_ms.load(std::memory_order_relaxed);
    snapshot.percent = static_cast<uint8_t>(
        expected == 0U ? 0U : std::min<uint32_t>(100U, elapsed * 100U / expected));
    snapshot.done = std::min(elapsed, expected);
    snapshot.total = expected;
  }
  else if (snapshot.active && snapshot.phase == UpdatePhase::kErasing)
  {
    const uint32_t elapsed =
        NowMs() - s_phase_start_ms.load(std::memory_order_relaxed);
    const uint32_t expected = EstimatedEraseMs(snapshot.total);
    const uint8_t estimated_percent = static_cast<uint8_t>(
        std::min<uint32_t>(99U, elapsed * 100U / expected));
    snapshot.percent = std::max(snapshot.percent, estimated_percent);
    if (snapshot.total != 0U)
    {
      const uint32_t estimated_done = static_cast<uint32_t>(
          std::min<uint64_t>(snapshot.total,
                             static_cast<uint64_t>(elapsed) * snapshot.total /
                                 expected));
      snapshot.done = std::max(snapshot.done, estimated_done);
    }
  }
  return snapshot;
}

}  // namespace XrDap
