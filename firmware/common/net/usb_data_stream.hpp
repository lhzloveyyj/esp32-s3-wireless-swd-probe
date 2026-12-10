// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace XrDap
{

/// N32 USB CDC 原始数据流（3335）和双向 OTA 中继（3336）。
class UsbDataStream
{
 public:
  /// @brief 安装 USB Host、等待 CDC 设备并启动 TCP 服务。
  /// @param core USB Host 和网络任务所在的核。
  bool Start(int core);

 private:
  static void TaskEntry(void* arg);
  void Run();

  int core_ = 0;
  bool started_ = false;
};

}  // namespace XrDap
