# STM32F103RCT6 离网能源监控终端

基于 STM32F103RCT6、CMake 和 ARM GCC 的嵌入式监控固件。项目使用 ST7789 横屏 LCD，采集电池 RS485 和逆变器/MPPT Modbus 数据，并通过 ESP8266 AT 指令连接 Wi‑Fi/TCP 服务端。LCD 为 320×240，页面采用局部差异刷新以减少重复绘制。

> 当前代码中，电池与逆变器数据由通讯驱动采集；环境传感器数据仍是演示值。请勿把演示值当作真实传感器测量结果。

## 功能概览

- ST7789 320×240 横屏 UI、中文字体及启动 Logo。
- 6 个可翻页界面：总览、逆变器、三路 MPPT、电池摘要、电池详情、外部传感器。
- USART3 电池 RS485 驱动：协议帧校验、异步轮询、重试、地址探测、数据有效位及通讯统计。
- USART2 逆变器 Modbus RTU 驱动：读取 A1 MPPT 和 B1 逆变器数据，检查 CRC、超时与异常响应。
- UART4 ESP8266 驱动：RX 中断环形缓冲区、非阻塞 AT 状态机、Wi‑Fi/TCP 重连、连接状态提示及定时测试数据发送。
- LCD 文本行缓存和局部刷新；按键支持消抖。
- CMake Presets 支持 Debug/Release；构建生成 ELF、HEX 和 BIN。

## 硬件与引脚

目标 MCU 为 STM32F103RCT6。请保证所有串口模块与 MCU 共地，并确认外接模块的 TTL 电平兼容 3.3 V。

### LCD、按键与指示灯

| 设备信号 | STM32 引脚 | 说明 |
| --- | --- | --- |
| ST7789 SCK | PB3 | 软件 SPI 时钟 |
| ST7789 MOSI/SDI | PB5 | 软件 SPI 数据输出 |
| ST7789 MISO/SDO | PB4 | 当前驱动不使用 |
| ST7789 CS | PA12 | 片选 |
| ST7789 D/C | PB6 | 命令/数据选择 |
| ST7789 RST | PA15 | LCD 复位 |
| ST7789 LEDK | PB7 | 背光控制；实际模块极性请按板卡验证 |
| 状态 LED | PB1 | 初始化时点亮 |
| Esc | PC0 | 进入总览/返回总览 |
| PageUp | PC2 | 上一页 |
| PageDown | PC3 | 下一页 |

按键为低电平按下并启用内部上拉。PB3、PB4、PA15 与 JTAG 引脚复用；LCD 初始化会关闭 JTAG-DP、保留 SW-DP，因此 PA13/PA14 仍可用于 ST-Link/SWD。不要在 USART 初始化或周期任务中重复改写 AFIO/SWJ 配置。更多 LCD GPIO 定义和初始化位于 `Modules/lcd_st7789.h`、`Modules/lcd_st7789.c`。

### 串口

| 接口 | STM32 引脚 | 参数 | 用途 |
| --- | --- | --- | --- |
| USART2 | PA2 TX、PA3 RX；PA1 方向控制 | 9600 bps、8N1 | A1/B1 逆变器 Modbus RTU |
| USART3 | PB10 TX、PB11 RX；PB13 DE/RE | 9600 bps、8N1 | 电池 RS485 |
| UART4 | PC10 TX、PC11 RX | 115200 bps、8N1 | ESP8266；固定引脚，不做重映射 |

半双工 RS485 收发器的 DI/RO 与 MCU TX/RX 交叉连接；方向控制脚须按收发器要求接到对应 DE/RE。UART4 的 PC10/PC11 与 USART3 的 PB10/PB11 独立，不占用相同引脚。

## 页面说明

1. **总览（1/6）**：显示电池、逆变器、MPPT、环境演示值和通讯状态；电池 SOC/电流有效时显示电量与能量流动动画。
2. **逆变器（2/6）**：显示 B1 逆变器数据、告警状态及 A1/B1 通讯状态。
3. **三路 MPPT（3/6）**：显示 A1 的三路光伏电压、电流、累计电量和告警/模块状态。
4. **电池摘要（4/6）**：SOC、电压、充放电电流、平均/最小 SOH、电池状态与数量。
5. **电池详情（5/6）**：单体、MOS、BMS 温度以及告警/保护状态。
6. **外部传感器（6/6）**：温度、湿度、风速、雨水演示值，并显示 Wi‑Fi/TCP 连接状态。当前这些环境数值在 `Modules/main.c` 中初始化为固定演示值，尚未接入传感器驱动。

启动时显示 Logo，按 Esc 进入总览；Esc 在其他页面返回总览。PageUp/PageDown 循环切换页面。电池、逆变器和 Wi‑Fi 服务在主循环中持续轮询，不因停留在启动画面或其他页面而停止。

## 通讯行为与配置

### 电池 RS485

电池驱动默认按 9600 bps、8N1 工作，轮询系统模拟量 `0x61`、告警/保护 `0x62`、充放电限值 `0x63` 和基本信息 `0x60`。默认探测地址 `0x12`，无响应时尝试 `0x02`；组地址由 `BATTERY_GROUP_ADDRESS`（0–7）控制。各数据字段带有效位，缺失/无效数据不会作为有效测量值显示。主要实现和公开数据结构见 `Modules/battery_rs485.c`、`Modules/battery_rs485.h`。

### 逆变器 Modbus RTU

USART2 以 9600 bps、8N1 与 A1、B1 设备通讯，按功能码 0x03 读取运行及固定信息；响应经过帧长、CRC、异常码和超时检查。RS485 方向由 PA1 控制，发送为高电平。调度及解析见 `Modules/inverter_modbus.c`、`Modules/inverter_modbus.h`。

### ESP8266 Wi‑Fi/TCP

UART4 使用 PC10/PC11、115200 bps、8N1。初始化后驱动依次探测 AT、关闭回显、切换 Station 模式、复位并等待 `ready`、连接 AP、设置单连接、建立 TCP。连接后每 5 秒发送一次 UTF‑8 测试消息；TCP 状态变化会更新总览和第六页的 4G 通讯提示。相关 API 包括 `WiFi_UART4_Init()`、`WiFi_UART4_PollService()`、`WiFi_UART4_IsConnected()` 和收发接口，定义于 `Modules/wifi_uart4.h`。

当前测试 AP 信息及 TCP 地址/端口直接写在 `Modules/wifi_uart4.c` 的 AT 命令中。部署到其他网络时请修改相应配置；不要把真实网络密码、令牌或生产服务凭据提交到公开仓库。

### 驱动 API

| 驱动 | 初始化 | 主循环服务 | 中断入口 |
| --- | --- | --- | --- |
| 电池 RS485 | `Battery_RS485_Init()` | `Battery_RS485_PollService()` | `USART3_IRQHandler()` |
| 逆变器 Modbus | `Inverter_Modbus_Init()` | `Inverter_Modbus_PollService()` | `USART2_IRQHandler()` |
| ESP8266 UART4 | `WiFi_UART4_Init()` | `WiFi_UART4_PollService()` | `UART4_IRQHandler()` |

以上服务由 `Modules/main.c` 的主循环周期调用。不要在中断处理函数中调用 LCD 绘制或长时间阻塞操作。

## 开发环境与构建

### 工具

- CMake 3.20 或更高版本
- Ninja
- GNU Arm Embedded Toolchain（包含 `arm-none-eabi-gcc`、`objcopy`、`size`）
- 可选烧录工具：`st-flash`、`stm32flash`、OpenOCD 或 STM32CubeProgrammer CLI

在 VS Code 中选择项目的 ARM GCC 工具链，并确保 CMake 能找到编译器和 Ninja。项目工具链定义在 `cmake/gcc-arm-none-eabi.cmake`。

### 配置、构建

在工程根目录运行：

```powershell
cmake --preset Debug
cmake --build --preset Debug
```

Release 构建：

```powershell
cmake --preset Release
cmake --build --preset Release
```

默认输出目录为 `build/Debug` 或 `build/Release`，包含 `stm32_1.elf`、`stm32_1.hex` 和 `stm32_1.bin`。链接脚本为 `System/stm32f103xc_flash.ld`。工程源文件列表见 `cmake/files.cmake`。

### 烧录

构建后按实际接线和已安装工具选择目标：

```powershell
cmake --build --preset Debug --target flash_stlink_fast
```

可用目标：

- `flash_stlink_fast`：使用 st-flash。
- `flash_stlink`、`flash_stlink_bin`：使用 OpenOCD。
- `flash_stlink_cube`：使用 STM32CubeProgrammer CLI。
- `flash`、`flash_hex`：使用 stm32flash 串口烧录。

这些目标仅在 CMake 检测到相应工具时创建。串口烧录默认参数为 COM4、115200 bps，可通过 CMake cache 变量 `STM32_SERIAL_PORT`、`STM32_BAUD_RATE` 修改。烧录后如使用串口 ISP，请将 BOOT0 恢复为低电平再复位运行。

## 项目结构

```text
.
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/                 # 交叉编译、编译选项和源文件列表
├── Modules/
│   ├── main.c             # 初始化、轮询主循环和 UI 页面
│   ├── battery_rs485.c    # 电池 RS485 协议驱动
│   ├── battery_pages.c    # 电池摘要/详情页面
│   ├── inverter_modbus.c  # A1/B1 Modbus 驱动
│   ├── wifi_uart4.c       # ESP8266 UART4 与 AT 状态机
│   ├── lcd_st7789.c       # ST7789 软件 SPI 驱动
│   ├── chinese_font.c     # 中文字库
│   └── startup_logo.c     # 启动 Logo 位图
├── System/                # 启动文件、CMSIS 设备头文件和链接脚本
└── build/                 # 本地构建输出（不提交）
```

协议参考文档位于仓库根目录：`RS485电池.txt`、`逆变模块协议.txt`、`wifi模块esp8266协议.txt`。

## 故障排查

- **LCD 黑屏/花屏**：检查 3.3 V、共地、CS/DC/RST/SCK/MOSI 接线；确认 LCD 初始化中的 JTAG-DP 关闭、SWD 保留设置没有被其他模块覆盖。
- **ST-Link 连接失败**：检查 PA13、PA14、GND 和目标板供电；不要禁用 SWD，也不要重复改写 AFIO/SWJ 设置。
- **电池无数据**：核对 PB10/PB11 交叉接线、PB13 方向电平、9600 bps、共地和组地址；先检查 `g_battery_data.last_error` 与错误计数。
- **逆变器无数据**：确认 USART2 的 PA2/PA3、PA1 方向控制、设备地址和 9600 bps；检查 `g_inverter_modbus_data.last_error`、在线状态及超时/CRC 计数。
- **Wi‑Fi 未连接**：核对 UART4 PC10/PC11 交叉接线、115200 bps、AP 配置和服务端可达性；Wi‑Fi 状态显示的是 AT/TCP 连接状态，不代表互联网连通性。
- **找不到烧录目标**：安装对应烧录工具并重新运行 CMake 配置；工具未安装时相应 CMake 目标不会生成。

## 版本说明

README 按当前仓库代码整理，最后更新：2026-11-27。硬件接线、协议单位和外部设备行为请以实际设备手册及现场测量结果为准。
