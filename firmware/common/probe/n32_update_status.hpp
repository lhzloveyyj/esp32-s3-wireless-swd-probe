// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace XrDap
{

/// N32 固件更新方式 / N32 firmware update transport.
enum class UpdateMode : uint8_t
{
  kNone,
  kSwd,
  kUsbOta,
};

/// N32 固件更新阶段 / N32 firmware update phase.
enum class UpdatePhase : uint8_t
{
  kIdle,
  kPreparing,
  kErasing,
  kProgramming,
  kInstalling,
  kVerifying,
  kRebooting,
  kComplete,
  kFailed,
};

struct N32UpdateSnapshot
{
  bool has_status;
  bool active;
  bool success;
  uint32_t generation;
  UpdateMode mode;
  UpdatePhase phase;
  uint8_t percent;
  uint32_t done;
  uint32_t total;
};

/// 供 UI 和网络状态上报共用的 N32 更新状态 / N32 update state shared by the UI and network
/// status reports.
namespace N32UpdateStatus
{

/// 启动 UDP 状态接收器；端口为 3242 / Start the UDP status receiver on port 3242.
bool Start(int core);
/// 开始一次更新，并清空上一轮结果 / Start an update and clear the previous result.
void Begin(UpdateMode mode, UpdatePhase phase, uint32_t total);
/// 更新阶段和进度 / Update phase and progress.
void Set(UpdatePhase phase, uint8_t percent, uint32_t done, uint32_t total);
/// 下载完成后启动 N32 本地升级阶段，并按预计耗时生成进度 / Start the N32 local
/// install phase after download and estimate its progress from the expected duration.
void BeginInstall(uint32_t expected_ms);
/// 驱动安装阶段超时判断 / Advance install-phase timeout handling.
void Tick();
/// 结束一次更新 / Finish an update.
void Finish(bool success);
/// 读取当前状态的线程安全快照 / Read a thread-safe snapshot.
N32UpdateSnapshot Get();

}  // namespace N32UpdateStatus

}  // namespace XrDap
