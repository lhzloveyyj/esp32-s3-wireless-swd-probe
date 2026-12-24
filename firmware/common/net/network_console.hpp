// SPDX-License-Identifier: Apache-2.0
#pragma once

// ESP 自身的无线文本终端，与 23 端口的 UART 透传分开。

#include <cstddef>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace XrDap
{

class HeapReport;
class WifiSettings;

class NetworkConsole
{
 public:
  NetworkConsole(WifiSettings& settings, HeapReport* heap);
  bool Start(int core);

 private:
  static void TaskEntry(void* arg);
  static bool SendAll(int fd, const char* text, size_t len = 0);
  static void HeapWrite(void* ctx, const char* text, size_t len);

  void Run();
  void ServeClient(int listen_fd, int fd);
  bool HandleCommand(int fd, char* line);
  void PrintHelp(int fd);
  void PrintStatus(int fd);
  void PrintData(int fd);
  void PrintMemory(int fd);
  void PrintTcpPorts(int fd);
  static void PrintPrompt(int fd);

  WifiSettings& settings_;
  HeapReport* heap_;
  int input_fd_ = -1;
  bool started_ = false;
};

}  // namespace XrDap
