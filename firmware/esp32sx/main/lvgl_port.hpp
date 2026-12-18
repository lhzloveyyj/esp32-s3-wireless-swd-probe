// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace XrDap
{

/// 把 LVGL 的对象分配接到 PSRAM。调用后该模块的 C 分配钩子才会被链接。
/// Connect LVGL object allocation to PSRAM; calling this also links the C allocation
/// hooks from this module.
void InstallLvglMemoryPort();

}  // namespace XrDap
