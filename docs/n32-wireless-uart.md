# N32 无线串口控制台

ESP32-S3 通过 UART1 把普通串口控制台映射到 TCP 23。该功能与 3241 端口的
CMSIS-DAP 无线烧录、UART0 命令行相互独立。

```text
PC -- TCP:23 <--> ESP UART1 <--> 普通 UART 控制台设备
```

## 接线

| 设备串口 | ESP32-S3 |
| --- | --- |
| TX | GPIO18，UART1 RX |
| RX | GPIO17，UART1 TX |
| GND | GND |

## 参数

| 项目 | 值 |
| --- | --- |
| Wi-Fi 热点 | `XR-DAP-S3` |
| 密码 | `12345678` |
| ESP 地址 | `192.168.4.1` |
| UART 控制台 TCP 端口 | `23` |
| ESP 无线命令行端口 | `3334` |
| N32 USB CDC 数据端口 | `3335` |
| N32 USB OTA 中继端口 | `3336` |
| 串口 | UART1，TX=GPIO17，RX=GPIO18 |
| 波特率 | `921600`，8N1，无流控 |
| DAP TCP 端口 | `3241` |
| ESP 命令行 | UART0，TX=GPIO43，RX=GPIO44，115200 8N1 |

## 使用

Linux：

```bash
nc 192.168.4.1 23
```

Windows 可使用 PuTTY，地址 `192.168.4.1`，端口 `23`，Raw 或 Telnet 模式均可。

ESP 对串口数据不做协议解析、不回显、不插入欢迎文字或控制数据。TCP 输入会原样写入
UART1；UART1 输入会原样发回 TCP。Telnet 客户端产生的 IAC 协商字节会被过滤。

同一时间只服务一个 TCP 客户端。没有客户端时，UART 输出会直接丢弃。

## ESP 无线命令行

ESP 自身的命令行独立监听 `3334`，不会和 23 端口的 UART 数据混流：

```bash
nc 192.168.4.1 3334
```

支持 `help`、`status`、`mem`、`tcp`、`heap`、`wifi status`、`wifi set`、
`wifi clear`、`clear` 和 `exit`。`status` 显示热点、运行时间、内部堆和 PSRAM；
`tcp` 列出 23、3334、3241、3335、3336 五个端口；`exit` 只关闭当前无线终端。

## N32 USB 数据

ESP32-S3 的原生 USB 作为 Host 连接 N32 USB CDC：

```text
VID:PID = 19F5:5741
tcp://192.168.4.1:3335
```

`3335` 是只读原始 CDC 字节流，不做协议解析。连接该端口后，ESP 开始缓存并转发
N32 USB 数据；没有客户端时数据丢弃。1 MiB 环形缓冲位于 PSRAM。

启用 USB Host 后，ESP32-S3 原生 USB-Serial/JTAG 不再作为 ESP 下载/调试口。ESP 的
烧录和命令行继续使用 UART0/CH340。

## N32 USB OTA

`3336` 提供原始双向 USB CDC 中继：

```text
PC <-> TCP 3336 <-> ESP USB Host <-> N32 USB CDC
```

PC 写入 3336 的字节会转发给 N32；N32 的响应会原样返回该 TCP 连接。ESP 不解析 OTA
协议，实际固件缓存、CRC 校验、写入和回滚由 N32 OTA 程序负责。3335 与 3336 各自使用
独立缓冲，不会互相混入数据流。
