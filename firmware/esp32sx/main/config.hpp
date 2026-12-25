// SPDX-License-Identifier: Apache-2.0
#pragma once

// 带原生 USB OTG 的 ESP32-S2、ESP32-S3 版 XR-DAP 的固定参数；各芯片共用的在
// probe_config.hpp。板型由 Kconfig 的 XRDAP_BOARD 选（S2 目标只有 S2 板）：
//   默认：ESP32-S3 开发板，SWCLK GPIO14、SWDIO GPIO13，UART0 控制台和 ESP 下载走板上
//         USB 转串口芯片；
//         GPIO48 的 RGB 灯（WS2812）显示状态。BOOT 键（GPIO0）只用于进下载模式：它接在
//         USB 转串口芯片的自动下载电路上，串口线的 DTR/RTS 能把它拉低，所以不当运行时
//         按键；清除 Wi-Fi 用电脑端（命令行 wifi clear 或 0x86）。
//   Lite：“高速无线 DAP 调试器 Lite”（ESP32-S3），SWCLK GPIO37；SWDIO 经 SGM3157 模拟
//         开关接到目标，开关的 IN（GPIO36）固定为低，NC 端的 GPIO47 当双向 SWDIO 用；
//         没有 USB 转串口芯片，不开串口链路；GPIO48 的 WS2812 显示状态，GPIO21 的按键
//         长按 5 s 清除 Wi-Fi（hold_button.hpp）。
//   S2：ESP32-S2FH4 板（芯片内 4 MB Flash，没有 PSRAM），SWCLK GPIO37，SWDIO GPIO35
//         （经 0 Ω 电阻，模拟开关不焊），nRESET GPIO40；没有 USB 转串口芯片，不开排针
//         串口；GPIO17 的 WS2812 显示状态，GPIO21 的按键长按 5 s 清除 Wi-Fi。
//         BOOT 键只用于下载。排针上的 TDI（GPIO38）、TDO（GPIO36）留给 JTAG，串口（GPIO42
//         TXD、GPIO41 RXD）固件不使用。单核：所有任务都在核 0。
//
// Fixed parameters of the XR-DAP firmware for the ESP32-S2 and ESP32-S3 with native USB
// OTG; shared ones are in probe_config.hpp. The board comes from Kconfig XRDAP_BOARD
// (the S2 target has only the S2 board):
//   Default: ESP32-S3 dev board, SWCLK GPIO14, SWDIO GPIO13, UART0 console and ESP
//            download through the on-board USB-UART chip; the RGB LED (WS2812) on
//            GPIO48 shows the state. The
//            BOOT key (GPIO0) is for download mode only: it sits on the USB-UART
//            auto-download circuit, where the serial DTR/RTS lines can pull it low, so it
//            is not a runtime button; Wi-Fi is cleared from the PC (console wifi clear or
//            0x86).
//   Lite:    "Wireless DAP Lite" (ESP32-S3), SWCLK GPIO37; SWDIO reaches the target
//            through an SGM3157 analog switch whose IN (GPIO36) is held low, so GPIO47 on
//            its NC side serves as the bidirectional SWDIO; no USB-UART chip, so no
//            serial link; the WS2812 on GPIO48 shows the state and holding the GPIO21
//            button for 5 s clears Wi-Fi (hold_button.hpp).
//   S2:      ESP32-S2FH4 board (4 MB flash in the package, no PSRAM), SWCLK GPIO37,
//            SWDIO GPIO35 (through a 0 ohm resistor, the analog switch not fitted),
//            nRESET GPIO40; no USB-UART chip, so no serial link;
//            the WS2812 on GPIO17 shows the state, holding the GPIO21 button for 5 s
//            clears Wi-Fi, and BOOT is
//            for download mode only. TDI (GPIO38) and TDO (GPIO36) on the header are kept
//            for JTAG; the header UART (GPIO42 TXD, GPIO41 RXD) is not used by the
//            firmware. Single core: every task runs on core 0.

#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "probe_config.hpp"
#include "sdkconfig.h"
#include "xrdap/probe/family.hpp"

namespace XrDap::Config
{
#if CONFIG_IDF_TARGET_ESP32S2
/// DAP_Info 产品名 / DAP_Info product name.
inline constexpr char kProductName[] = "XR-DAP-S2";
/// USB 产品名；probe-rs、pyOCD 按其中的 "CMSIS-DAP" 认设备 / USB product name; probe-rs
/// and pyOCD recognise the device by "CMSIS-DAP" in it.
inline constexpr char kUsbProductName[] = "XR-DAP-S2 CMSIS-DAP";
/// mDNS TXT 里的芯片名 / Chip name in the mDNS TXT.
inline constexpr char kChipName[] = "esp32s2";
/// USB 设备版本号（XRDAP-Core family.hpp）/ USB device release (XRDAP-Core family.hpp).
inline constexpr uint16_t kUsbBcdDevice = Family::kBcdEsp32S2;
#else
/// DAP_Info 产品名 / DAP_Info product name.
inline constexpr char kProductName[] = "XR-DAP-S3";
/// USB 产品名；probe-rs、pyOCD 按其中的 "CMSIS-DAP" 认设备 / USB product name; probe-rs
/// and pyOCD recognise the device by "CMSIS-DAP" in it.
inline constexpr char kUsbProductName[] = "XR-DAP-S3 CMSIS-DAP";
/// mDNS TXT 里的芯片名 / Chip name in the mDNS TXT.
inline constexpr char kChipName[] = "esp32s3";
/// USB 设备版本号（XRDAP-Core family.hpp）/ USB device release (XRDAP-Core family.hpp).
inline constexpr uint16_t kUsbBcdDevice = Family::kBcdEsp32S3;
#endif

#if CONFIG_XRDAP_BOARD_S2
/// SWCLK 引脚 / SWCLK pin.
constexpr int kSwclkGpio = 37;
/// SWDIO 引脚 / SWDIO pin.
constexpr int kSwdioGpio = 35;
/// SWDIO 模拟开关的选择脚，-1 表示没有 / Select pin of the SWDIO analog switch; -1 when
/// there is none.
constexpr int kSwdioSelectGpio = -1;
/// 目标 nRESET 引脚（开漏，上电释放），-1 表示没有 / Target nRESET pin (open drain,
/// released at power-up); -1 when there is none.
constexpr int kNresetGpio = 40;
/// 排针没有串口链路 / No serial link on the header.
constexpr bool kSerialLink = false;
/// S2 板没有接无线串口 / The S2 board has no wireless UART wiring.
constexpr bool kWirelessUartBridge = false;
/// S2 板不使用 X1 的第二路数据串口 / The S2 board does not use the X1 second data UART.
constexpr bool kUartDataBridge = false;
/// 状态灯（WS2812，3.3 V 供电）数据脚 / Status light (WS2812, 3.3 V supply) data pin.
constexpr int kStatusLedGpio = 17;
/// Wi-Fi 清除按键（按下接地）/ Wi-Fi clear button (shorts to ground).
constexpr int kWifiButtonGpio = 21;
#elif CONFIG_XRDAP_BOARD_LITE
/// SWCLK 引脚 / SWCLK pin.
constexpr int kSwclkGpio = 37;
/// SWDIO 引脚 / SWDIO pin.
constexpr int kSwdioGpio = 47;
/// SWDIO 模拟开关的选择脚，启动时拉低让 kSwdioGpio 接通目标；-1 表示没有 / Select pin of
/// the SWDIO analog switch, driven low at start-up to connect kSwdioGpio to the target;
/// -1 when there is none.
constexpr int kSwdioSelectGpio = 36;
/// 目标 nRESET 引脚，-1 表示没有 / Target nRESET pin; -1 when there is none.
constexpr int kNresetGpio = -1;
/// 是否启用串口 DAP 链路；Lite 板没有 USB 转串口芯片 / Enable the serial DAP link; the
/// Lite board has no USB-UART chip.
constexpr bool kSerialLink = false;
/// Lite 板没有接无线串口 / The Lite board has no wireless UART wiring.
constexpr bool kWirelessUartBridge = false;
/// Lite 板不使用 X1 的第二路数据串口 / The Lite board does not use the X1 second data
/// UART.
constexpr bool kUartDataBridge = false;
/// 状态灯（WS2812）数据脚 / Status light (WS2812) data pin.
constexpr int kStatusLedGpio = 48;
/// Wi-Fi 清除按键（按下接地）/ Wi-Fi clear button (shorts to ground).
constexpr int kWifiButtonGpio = 21;
#else
/// SWCLK 引脚 / SWCLK pin.
constexpr int kSwclkGpio = 14;
/// SWDIO 引脚 / SWDIO pin.
constexpr int kSwdioGpio = 13;
/// SWDIO 模拟开关的选择脚，-1 表示没有 / Select pin of the SWDIO analog switch; -1 when
/// there is none.
constexpr int kSwdioSelectGpio = -1;
/// 目标 nRESET 引脚，-1 表示没有 / Target nRESET pin; -1 when there is none.
constexpr int kNresetGpio = -1;
/// 是否启用串口 DAP 链路（libxr Topic 帧），走板上 USB 转串口芯片接的 UART0，因此系统
/// 日志控制台已关闭 / Enable the serial DAP link (libxr Topic frames) on UART0, wired to
/// the on-board USB-UART chip, so the system log console is disabled.
constexpr bool kSerialLink = false;
/// X1 原 UART1 控制台改接 UART2，并保持 TCP 3335。
/// The former UART1 console is wired to UART2 on X1 and remains available on TCP 3335.
constexpr bool kWirelessUartBridge = true;
/// X1 的原 USB 数据流改用 UART1 并对应 TCP 23。
/// The former USB data stream uses UART1 on X1 and is exposed on TCP 23.
constexpr bool kUartDataBridge = true;
/// 当前板子不使用状态灯，释放 GPIO48。
/// The current board has no status light; GPIO48 is left free.
constexpr int kStatusLedGpio = -1;
/// 没有 Wi-Fi 清除按键，BOOT 键只用于下载模式（见文件开头）/ No Wi-Fi clear button; the
/// BOOT key is for download mode only (see the top of this file).
constexpr int kWifiButtonGpio = -1;
#endif

/// 按住 Wi-Fi 清除按键多久才清除 / How long the Wi-Fi clear button must be held.
constexpr uint32_t kWifiClearHoldMs = 5000;

/// 独立无线下载模式使用 ESP 自建热点，不连接外部路由器。热点名由探针出厂 MAC 生成：
/// DAP_<MAC 后 4 位> / Standalone wireless download mode uses an ESP-created access point
/// instead of joining an external router. Its name is derived from the factory MAC:
/// DAP_<last 4 digits of the MAC>.
inline constexpr char kSoftApPassword[] = "12345678";
inline constexpr uint8_t kSoftApChannel = 1;
inline constexpr uint8_t kSoftApMaxClients = 4;

/// USB 保留给 ESP32-S3 自带 USB-Serial/JTAG；N32 的 CMSIS-DAP 只走 Wi-Fi/TCP。
/// USB is reserved for the ESP32-S3 built-in USB-Serial/JTAG; the N32 CMSIS-DAP is
/// available only over Wi-Fi/TCP.
inline constexpr bool kUsbDapEnabled = false;

/// libxr 定时器任务优先级 / libxr timer task priority.
constexpr unsigned kLibxrTimerPriority = 3;

#if CONFIG_IDF_TARGET_ESP32S2
/// 所有任务所在的核（S2 为单核）/ Core running every task (the S2 is single-core).
constexpr int kSwdCore = 0;
// 单核 S2：执行任务高于 Wi-Fi(23) / lwIP(18)，中断仍可抢占。它在没有事做时阻塞，
// 每帧之后仍留 max(15 us, 周期/8, 帧耗时/4) 给其他任务。
// Single-core S2: the execution task preempts Wi-Fi (23) / lwIP (18), but not interrupts.
// It blocks when it has nothing to do and retains the Core's bounded inter-frame gap.
/// 执行任务优先级 / Execution task priority.
constexpr unsigned kDapPriority = 24;
static_assert(kDapPriority < configMAX_PRIORITIES,
              "DAP task priority must fit the FreeRTOS priority range");
/// libxr 定时器任务的栈 / Stack of the libxr timer task.
constexpr uint32_t kLibxrTimerStack = 4096;
#else
/// SWD 位带、执行任务（DAP 命令和采样）和网络服务所在的核。专用 GPIO 只能在创建它的核
/// 上访问；USB 中断、Wi-Fi、lwIP 在核 0，所以用核 1 / Core for SWD bit-banging, the
/// execution task (DAP commands and sampling) and the network server. Dedicated GPIO is
/// only accessible from its creating core; USB interrupts, Wi-Fi and lwIP live on core
/// 0, hence core 1.
constexpr int kSwdCore = 1;
/// 执行任务优先级，为 SWD 核上最高 / Execution task priority, the highest on the SWD
/// core.
constexpr unsigned kDapPriority = 14;
/// libxr 定时器任务的栈 / Stack of the libxr timer task.
constexpr uint32_t kLibxrTimerStack = 8192;
#endif

/// 串口 UART 号 / Serial UART number.
constexpr int kSerialUart = 0;
#if CONFIG_IDF_TARGET_ESP32S2
/// 排针 TXD（接 USB 转串口的 RX）/ Header TXD (connect to USB-UART RX).
constexpr int kSerialTxGpio = 42;
/// 排针 RXD（接 USB 转串口的 TX）/ Header RXD (connect to USB-UART TX).
constexpr int kSerialRxGpio = 41;
/// 排针串口速率 / Header UART baud rate.
constexpr uint32_t kSerialBaud = 115200;
#else
/// 串口 TX 引脚 / Serial TX pin.
constexpr int kSerialTxGpio = 43;
/// 串口 RX 引脚 / Serial RX pin.
constexpr int kSerialRxGpio = 44;
/// 串口波特率，取板上 USB 转串口芯片（CH343）能稳定工作的最高速率 / Serial baud rate,
/// the highest the on-board USB-UART chip (CH343) runs reliably.
constexpr uint32_t kSerialBaud = 4000000;
#endif
#if CONFIG_IDF_TARGET_ESP32S2
/// 应用命令行使用 UART0：GPIO41 为 RX，GPIO42 为 TX / Application console UART0:
/// GPIO41 is RX and GPIO42 is TX.
constexpr int kConsoleRxGpio = 41;
constexpr int kConsoleTxGpio = 42;
#else
/// 应用命令行使用 UART0：GPIO43 接外部 RX，GPIO44 接外部 TX / Application console
/// UART0: GPIO43 drives external RX and GPIO44 receives external TX.
constexpr int kConsoleRxGpio = 44;
constexpr int kConsoleTxGpio = 43;
#endif
/// 命令行波特率 / Console baud rate.
constexpr uint32_t kConsoleBaud = 115200;
/// 串口 DAP 任务优先级 / Serial DAP task priority.
constexpr unsigned kSerialPriority = 12;

/// X1 控制台串口：UART2，默认 TX=GPIO20、RX=GPIO19，921600 8N1，TCP 23。
/// X1 console UART: UART2, default TX=GPIO20 and RX=GPIO19, 921600 8N1, TCP 23.
constexpr int kWirelessUartPort = 2;
constexpr int kWirelessUartTxGpio = CONFIG_XRDAP_X1_UART2_TX_GPIO;
constexpr int kWirelessUartRxGpio = CONFIG_XRDAP_X1_UART2_RX_GPIO;
constexpr uint32_t kWirelessUartBaud = 921600;
constexpr uint16_t kWirelessUartTcpPort = 23;
/// X1 数据串口：原 USB 数据流改接 UART1，默认 TX=GPIO18、RX=GPIO17，TCP 3335。
/// X1 data UART: the former USB data stream now uses UART1, default TX=GPIO18,
/// RX=GPIO17, TCP 3335.
constexpr int kUartDataPort = 1;
constexpr int kUartDataTxGpio = CONFIG_XRDAP_X1_UART1_DATA_TX_GPIO;
constexpr int kUartDataRxGpio = CONFIG_XRDAP_X1_UART1_DATA_RX_GPIO;
/*
 * X1 的 UART1 在普通遥测和 DAP OTA 时使用同一个 2 Mbps 配置。DAP 不透传或
 * 重新协商波特率，因此该值必须与 N32 UART4 及上位机 OTA 脚本保持一致。
 */
constexpr uint32_t kUartDataBaud = 2000000;
constexpr uint16_t kUartDataTcpPort = 3335;
/*
 * DAP 固定提供 TCP 3336，不增加开关或宏：连接期间暂停 3335 数据会话，
 * 独占 UART1 完成 N32 OTA；断开后自动恢复普通数据端口。
 */
constexpr uint16_t kUartOtaTcpPort = 3336;
/// ESP 自身无线命令行端口 / ESP wireless command console port.
constexpr uint16_t kNetworkConsoleTcpPort = 3334;

/*
 * 设备信息页显示的硬件型号。
 *
 * 当前 x1-uart2 分支使用的是 X1 Pro 硬件与双串口数据路径，因此直接使用编译期
 * 常量，不在运行时猜测硬件；后续把设备信息页同步到 N1 分支时，将该值改为 "N1"
 * 即可。字符串由 hz_font_sg_24 完整 ASCII 字体渲染，无需增加字体资源。
 */
inline constexpr char kDeviceModelName[] = "X1 Pro";

/// 电压检测输入：GPIO8 对应 ESP32-S3 ADC1_CH7，经两个 10 kΩ 电阻 1:1 分压。
/// Voltage-sense input: GPIO8 is ESP32-S3 ADC1_CH7, divided 1:1 by two 10 kΩ resistors.
constexpr int kAdcVoltageGpio = 8;
constexpr int kAdcVoltageChannel = 7;
/// 两个 10 kΩ 电阻把输入电压分成一半，ADC 读数乘 2 得到实际电压。
/// Two 10 kΩ resistors halve the input; scale the ADC reading by 2.
constexpr float kAdcVoltageScale = 2.0f;

/// 1.47 英寸 172x320 ST7789 面板，按 320x172 横屏显示。
/// The 1.47-inch 172x320 ST7789 panel is used in 320x172 landscape orientation.
constexpr int kDisplayWidth = 320;
constexpr int kDisplayHeight = 172;
/// 面板有效区位于控制器 240x320 显存的中间，横屏后对应 y 方向 34 像素偏移。
/// The active area is centered in the controller's 240x320 memory; after swapping axes
/// this becomes a 34-pixel y offset in landscape orientation.
constexpr int kDisplayOffsetX = 0;
constexpr int kDisplayOffsetY = 34;
/// 横屏方向（MX | MV | BGR）。若显示旋转 180 度改为 0xA8；若红蓝互换，清除 0x08。
/// Landscape direction (MX | MV | BGR). Use 0xA8 to rotate 180 degrees; clear 0x08 when
/// red and blue are exchanged.
constexpr uint8_t kDisplayMadctl = 0x68;
/// 常见 ST7789 面板需要反色输出才能显示正确颜色；不需要时改为 false。
/// Most ST7789 panels need color inversion; set this to false when colors look inverted.
constexpr bool kDisplayInverted = true;
/// SPI2 显示屏引脚 / SPI2 display pins.
constexpr int kDisplaySclkGpio = 9;
constexpr int kDisplayMosiGpio = 10;
constexpr int kDisplayResetGpio = 11;
constexpr int kDisplayDcGpio = 12;
constexpr int kDisplayCsGpio = 21;

/// CST816D 电容触摸，I2C 地址 0x15。
/// CST816D capacitive touch, I2C address 0x15.
constexpr uint8_t kTouchAddress = 0x15;
constexpr int kTouchSdaGpio = 48;
constexpr int kTouchSclGpio = 47;
constexpr int kTouchIntGpio = 39;
constexpr int kTouchResetGpio = 38;
/// CST816D 的原始 X/Y 轴与横屏显示方向垂直，需要交换后再映射到 320x172。
/// The raw CST816D X/Y axes are perpendicular to the landscape display and must be
/// swapped before mapping to 320x172.
constexpr bool kTouchSwapXY = true;
constexpr bool kTouchInvertX = false;
constexpr bool kTouchInvertY = false;
/// CST816D 原始 X/Y 坐标量程：X 为 0–319，Y 为 0–171。
/// Raw CST816D coordinate ranges: X is 0-319 and Y is 0-171.
constexpr uint16_t kTouchRawWidth = 320;
constexpr uint16_t kTouchRawHeight = 172;
}  // namespace XrDap::Config
