# N32 无线 SWD 烧录调试记录

日期：2026-12-09

## 目标

- 不使用 J-Link，通过 ESP32-S3 的 SWD 无线烧录 N32。
- 保留 N32 Bootloader，只擦除并写入应用区 `0x08020000` 起的固件。
- ESP 自身 USB 保留为 USB-Serial/JTAG，不再枚举为 `CMSIS-DAP`。
- N32 的 CMSIS-DAP 只通过 ESP 自建 Wi-Fi 热点提供。
- 不修改 `/home/lhz/workspace/BedCleanerSortware_N32` 中的 N32 应用代码。

## 硬件连接

| ESP32-S3 | N32 |
|---|---|
| GPIO14 | SWCLK |
| GPIO13 | SWDIO |
| GND | GND |

N32 的 `NRST` 没有连接。烧录依赖 SWD 调试接口，不依赖硬件复位引脚。

USB 连接 ESP 时，设备为：

```text
303a:1001 Espressif USB JTAG/serial debug unit
```

它用于 ESP 自己的串口/JTAG，不作为 N32 的 USB CMSIS-DAP。

## 链路

```text
PC pyOCD
  -> TCP 192.168.4.1:3241
  -> ESP32-S3 CMSIS-DAP TCP 服务
  -> GPIO14/GPIO13 位带 SWD
  -> N32G45x
```

ESP 热点参数：

```text
SSID: XR-DAP-S3
密码: 12345678
IPv4: 192.168.4.1
信道: 1
带宽: 20 MHz
TCP DAP 端口: 3241
```

PC 侧关闭 Wi-Fi 省电。热点信道和无线省电状态会直接影响 DAP 短请求的往返稳定性。

## PSRAM 与内部 RAM

ESP32-S3 使用 8 MiB Octal PSRAM，频率 80 MHz。Flash 使用 DIO 模式，避免与 Octal PSRAM
配置冲突。

- 允许 `.bss` 放到 PSRAM。
- TCP DAP 约 8 KiB 会话缓冲放在 PSRAM。
- WiFi/lwIP 的静态 BSS 可以放在 PSRAM，但动态收发缓冲保留在内部 RAM，避免增加无线实时延迟。
- USB DMA、SWD 热路径和中断数据保留在内部 RAM。

当前构建静态 DIRAM 剩余约 124965 字节。运行后内部堆空闲约 109055 字节，PSRAM 空闲约
8.35 MB。

## ESP UART0 控制台和下载

ESP 命令行和 ESP 固件下载统一使用 UART0/CH340：

```text
GPIO43 -> CH340 RX
GPIO44 <- CH340 TX
115200 8N1
Linux 设备: /dev/ttyUSB0
```

ESP-IDF 自带控制台关闭，由应用独占 UART0。已验证命令：

```text
help
heap
wifi status
```

当前 CH340 的 DTR/RTS 没有连接 ESP 的 EN/BOOT，不能自动进入 ROM 下载模式。通过 UART0
下载时：

1. 按住 `BOOT`。
2. 按一次 `RST`，或给 ESP 重新上电。
3. 松开 `BOOT`。
4. 在 `firmware/esp32sx/build` 中执行：

```bash
python -m esptool --chip esp32s3 -p /dev/ttyUSB0 -b 460800 \
  --before no-reset --after hard-reset write-flash @flash_args
```

由于 RTS 没有接 EN，`hard-reset` 后仍需手动按一次 `RST` 才会启动应用。ESP 原生
USB-Serial/JTAG 仍保留，可继续用于下载和调试。

## N32 烧录范围

- 目标设备：`n32g457vel7`
- CMSIS Pack：`NSING.N32G45x_DFP.1.0.7.pack`
- 应用起始：`0x08020000`
- 当前测试固件范围：`0x08020000..0x080737ff`
- 固件长度：342016 字节
- 擦除粒度：2048 字节

不得擦除 `0x08000000` 起的 Bootloader，也不得覆盖 `0x0807FFE0` 的密钥区域。

## 速度演进

| 方案 | 完整流程 | 结果 |
|---|---:|---|
| 100 kHz，1024 字节 DAP 包 | 是 | 约 3.7 kB/s |
| 500 kHz | 是 | 约 7.4 kB/s |
| 750 kHz，1024 字节包 | 是 | 约 10–11 kB/s |
| 4 KB 包，单缓冲 RAM 编程器 | 是 | 13.66 kB/s |
| 4 KB 包，双缓冲 RAM 编程器 | 是 | 16.33–18.18 秒，18.37–20.46 kB/s |

最终连续两次默认入口测试：

```text
complete: 18.179s, 18.37 KiB/s
complete: 16.328s, 20.46 KiB/s
```

当前速度约为最初 3.7 kB/s 的 5 倍。J-Link 在该目标上约为 34 kB/s，差距主要来自 pyOCD 的擦除事务、无线往返和目标端 Flash 写入时间。

## 当前快速烧录流程

`flash_n32.sh` 默认调用 `n32_fast_flash.py`，流程如下：

1. 使用 pyOCD CLI 按扇区擦除 ELF 实际覆盖的应用区。
2. 通过 TCP CMSIS-DAP 连接 N32，暂停内核并停止调试暂停期间的 IWDG。
3. 把临时 Thumb RAM 编程器写入 N32 SRAM。
4. 使用两个 32 KiB 缓冲区交替上传固件块。
5. N32 写当前块时，PC 同时上传下一块。
6. RAM 编程器每页解锁一次 Flash，每页只置一次 PG 位，连续写入该页。
7. 使用目标端 FNV-1a 与字和校验验证整个应用区。
8. 复位并运行 N32。

RAM 布局：

| 地址 | 用途 |
|---|---|
| `0x2000D000` | RAM 编程器栈顶 |
| `0x2000E000` | RAM 编程器代码 |
| `0x2000F000` | 返回断点桩 |
| `0x20010000` | 缓冲区 A，32 KiB |
| `0x20018000` | 缓冲区 B，32 KiB |

RAM 编程器和校验函数只存在于本次下载过程中，不写入 N32 Flash，也不改变 N32 应用代码。

## 使用方法

正常烧录：

```bash
cd /home/lhz/workspace/esp_swd_probe
./flash_n32.sh
```

指定 ELF：

```bash
./flash_n32.sh /path/to/app.elf
```

调整 SWD 时钟：

```bash
N32_SWD_SPEED=750k ./flash_n32.sh
```

回退到原始 pyOCD 烧录路径：

```bash
N32_FAST_FLASH=0 ./flash_n32.sh
```

直接查看 TCP DAP 通信统计：

```bash
XRDAP_STATS=1 ./flash_n32.sh
```

## 失败和已排除方案

### 150 kHz 仍出现 No ACK

早期测试中，150 kHz 在写入阶段出现 `No ACK`。后续确认部分失败与 N32 前一次异常状态未完全断电、DAP 请求流水和无线抖动有关，不能只看 SWD 时钟判断稳定性。

### 850/900 kHz 不稳定

连接和短时间访问可以成功，但完整擦除/编程会随机超时。最终采用稳定的 750 kHz，而不是追求瞬时高频。

### DAP 多请求流水不稳定

`kDapPacketCount=2/4` 曾在擦除或编程阶段造成 `No ACK`。当前继续使用严格一问一答，`kDapPacketCount=1`。

### 8 KB DAP 包没有收益

4 KB 和 8 KB 包的完整时间基本一致。最终使用 4 KB，兼顾 RAM 占用和吞吐。

### S3 SWD 中断临界区方案失败

在每个 SWD Transfer 外层增加 S3 临界区后，擦除会出现超时，已撤回。

### 连续跨页保持 PG 位会写入错误

保持 PG 位跨越多个 2 KiB 页时，目标端校验和不一致。RAM 编程器必须在每个 2 KiB 页重新进入 N32 的页编程状态。

### 目标端整段擦除循环失败

在 RAM 中连续执行 167 个扇区擦除会卡住。当前保留 pyOCD 的逐扇区擦除路径，只优化编程阶段。

## 异常恢复

如果烧录过程中出现 `No ACK`、DP IDR 无法读取或目标完全无响应：

1. 停止烧录进程。
2. 给 N32 完全断电 3 秒以上。
3. 重新上电。
4. 重新运行 `./flash_n32.sh`。

普通软件复位有时不能恢复失败后的 SWD 状态，必须彻底断电。

## 注意事项

- 不要同时连接 J-Link 和 ESP 的 SWCLK/SWDIO。
- 烧录前确认 J-Link 的 SWD 线已经从 N32 上断开。
- N32、ESP 必须共地。
- 应用区 ELF 不应覆盖 Bootloader 或密钥区。
- 如果 ESP 热点重新编译或配置变化，应重新确认 USB 仍为 `303a:1001`，而不是 CMSIS-DAP。
