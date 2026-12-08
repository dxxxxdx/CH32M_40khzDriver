# 使用 CMake 编译

在本目录执行：

```sh
cmake -S . -B build
cmake --build build --parallel
```

默认使用本机已安装的 WCH GCC 15.2.0，目标编译参数使用 `-Og`，保留调试信息。
CMake 默认生成 Makefile；也可以在首次配置时加 `-G Ninja` 使用 Ninja。

项目操作约定：自动操作仅修改源码和编译，烧录由用户手动进行，不自动执行下载、复位或运行板端验证。

编译产物位于 `build/`：

- `CH32M_40khzDriver.elf`：带调试信息的程序。
- `CH32M_40khzDriver.hex`：Intel HEX 固件。
- `CH32M_40khzDriver.bin`：裸二进制固件，起始地址由 `Ld/Link.ld` 定义为 `0x00000000`。
- `CH32M_40khzDriver.map`：链接布局和符号。
- `compile_commands.json`：供编辑器使用的编译命令。

如果本机能找到 `eanaly`，每次链接完成后还会自动导出：

- `build/elf_layout_output/symbols.csv`：符号名称、大小、地址等。
- `build/elf_layout_output/sections.csv`：各段大小和布局。

也可以手动重新分析已有固件：

```sh
(cd build && eanaly CH32M_40khzDriver.elf)
```

## 指定其他位置的 WCH GCC 15

工具链目录应包含 `bin/riscv32-wch-elf-gcc`：

```sh
cmake -S . -B build -DWCH_TOOLCHAIN_ROOT="/path/to/RISC-V Embedded GCC15"
cmake --build build --parallel
```

也可以将该工具链的 `bin` 目录加入 `PATH`，或在首次配置前设置环境变量 `WCH_TOOLCHAIN_ROOT`。
更换编译器时请使用新的构建目录。

## 工程设置

- 沿用 `参考.wvproj` 中的 WCH 扩展、位操作指令及 `ilp32` ABI。
- 沿用 `Startup/startup_ch32m030.S` 和 `Ld/Link.ld`：Flash 64 KiB，RAM 12 KiB，栈 2 KiB。
- 使用 newlib-nano 和 nosys，不引入额外的标准启动文件。
- 自动收集 `User/*.c` 和 `Peripheral/src/*.c`；新增这些目录中的 C 文件后直接重新构建即可。
- `BSP/BSP_Clock.c` 和 `BSP/BSP_UART.c` 显式加入构建，分别负责系统时钟/时基及日志串口。
- `BSP/BSP_Init.h` 为板级公共入口，同时提供各 BSP 接口；`BSP_Init()` 依次执行 PA7 指示灯、UART、电源电压采样和 PD 阻塞初始化，后续外设初始化按依赖顺序加入该函数。时钟与 1 ms 时基在防变砖检查前由启动汇编初始化。
- `log/log.c` 和 `log/log_ch32.c` 显式加入构建，分别负责日志缓冲/服务及本板 UART DMA 绑定。
- 当前应用是根目录 `main.c` 中的 PA7 寄存器闪灯 demo，系统时钟由 `User/system_ch32m030.c` 配置。
- 主频在 `User/system_ch32m030.h` 编译期选择；`SystemCoreClock` 为常量宏，`SystemCoreClockUpdate()` 仅保留空兼容入口。
- 这些命令仅编译，不会连接调试器或烧录芯片。

## 启动时基与防变砖按键

启动汇编在 RAM 初始化、向量表配置完成后，依次调用 `BSP_Clock_Init()`、`BSP_SysTick_Init()`，使能全局中断后调用 `BrickDefender()`，最后进入 `main()`。

- `BSP/BSP_Clock.h` 导出 `Systick_1ms`，每 1ms 加 1；使用者通过 `BSP_GetTick1ms()` 读取，进入 `main()` 后继续计数。
- `BrickDefender()` 内直接用寄存器仅配置 PA11 上拉输入，其他 GPIO 留给后续初始化。
- 上电按键窗口为 100ms：每个 1ms tick 采一次 PA11，共 100 次。任意一次为低就锁存，采样结束后永久停在 `while(1)`，直到复位。
- 100 次都为高时，继续等满 `BRICKDEFENDER_DELAY_MS`（默认 300ms）再进入 `main()`。100ms 采样已经包含在总等待内，不额外叠加。
- 正常启动期间以及按键驻留期间，这个函数都不接管 PA2/PA3 的 CC/调试复用。恢复方式为按住 SW1 上电或复位，随后由用户手动连接调试器重烧。
- PA7 demo 使用全局 tick，每 500 个计数翻转一次，约 500ms。计算时间差用无符号减法，例如 `(uint32_t)(BSP_GetTick1ms() - start)`，以处理计数回绕。

SysTick 由启动时基统一占用。原版 `Debug/debug.c` 中的 `Delay_Us()` / `Delay_Ms()` 会重配 SysTick，不能与这个共享时基混用；应用代码应使用 tick 或其他定时资源计时。

## UART 日志

日志使用 USART1 重映射 3，固定配置为 **115200、8N1，仅发送**。H2.1/PB1 接串口适配器 RX，H2.2 接适配器 GND；PB1 同时连接 Type-C 的 D−，日志期间由串口独占该引脚。

`main()` 在防变砖检查返回后调用 `BSP_Init()`，由其调用 `BSP_UART_Init()`，再通过 `LOG("...\r\n")` 将启动日志写入缓冲，并在主循环持续调用 `LogService(&g_Log)`。日志接口由 `log/log_ch32.h` 提供。

`log/log_ch32.c` 静态分配一个 **2048 字节**的环形缓冲，另有少量读写位置及平台接口状态。`LOG(text)` 仅复制零结尾字符串到 RAM，不查询外设、不启动发送、不自动添加换行，返回实际入队字节数。空字符串或空间不足时返回 0，空间不足时整条丢弃新日志，不覆盖已有或在途数据。

其他日志宏同样只写缓冲，参数各求值一次，不依赖 `printf` 或动态分配：

| 宏 | 输出形式 |
| --- | --- |
| `LOG_U32(value)` | 无符号十进制，覆盖完整 `uint32_t` 范围 |
| `LOG_I32(value)` | 有符号十进制，支持 `INT32_MIN` |
| `LOG_HEX8(value)` | `0xAB`，仅输出低 8 位 |
| `LOG_HEX16(value)` | `0x1234`，仅输出低 16 位 |
| `LOG_HEX32(value)` / `LOG_HEX(value)` | `0x00001234`，固定八位大写 HEX |
| `LOG_BYTES(data, length)` | 按内存顺序展开为 `01 AB FF`，无前缀或末尾空格 |
| `LOG_NL()` | 添加 `\r\n` |

数字或字节展开结果必须整体放得下才会写入，失败返回 0；字节数组展开长度为 `3 × length - 1`，先检查容量再计算，超长输入不会绕过容量限制。多个宏拼接一行时，各次调用分别按容量规则入队，不自动附加分隔符。

只有 `LogService()` 调用平台发送接口，使能 USART1 TX 对应的 DMA1 通道 6。服务轮询 DMA 完成及 UART TC，关闭 DMA 后归还对应区间；跨缓冲区末尾的数据分两次发送。DMA 中断保持关闭，不在中断中自动接续发送。服务发现 DMA 出错时保留队列，下一次服务重试，出错前已经发出的前缀可能重复。

日志写入和服务均仅在主循环中串行调用，不支持中断调用或重入。日志组件管理串口期间，不混用 `BSP_UARTLog_Block()`、`BSP_UARTTransmit_Block()` 或原厂 `printf`，避免字节流互相穿插。

`BSP_GetUARTTransmitComplete()` 直接读取硬件发送完成状态。栅极使能的 `BSP_GetGateDriverEnabled()` / `BSP_SetGateDriverEnabled()` 当前仅声明接口，尚未实现或接入输出。

## 电源电压检测

`BSP/BSP_AnalogDevice/BSP_SourceVoltageDetect.h` 提供初始化、读取及保护接口，由 `BSP_Init.h` 统一包含。`BSP_Init()` 先调用 `BSP_SourceVoltageDetect_Init()`，将PB4配置为VHV分压监测及ADC IN17；ADC使用HCLK/8、59.5周期采样，初始化期间完成自校准。PD协商前按需软件触发，最终档位确定后由 `BSP_SourceVoltageWatchdog_Init()` 开启规则组连续采样及电压看门狗中断，不生成每次转换完成中断。

需要读取时调用 `BSP_GetSourceVoltage_mV()`：等待一次新转换，按 `raw × 3300 × 11 / 4095` 四舍五入换算为母线毫伏值。结果使用VDD33标称3.3 V，精度受实际参考电压与分压电阻误差影响，不缓存读数，也不需要Service；调用方在主循环串行读取IN17，不重配ADC1。

过压、欠压偏差分别由 `BSP_SOURCE_VOLTAGE_OVERVOLTAGE_PERCENT` 和 `BSP_SOURCE_VOLTAGE_UNDERVOLTAGE_PERCENT` 配置，默认各25%，相对于PD最终选定档位计算。20 V对应15～25 V，9 V对应6.75～11.25 V，5 V对应3.75～6.25 V；初始化输出 `[VBUS] watchdog target=... low=... high=...`。上门限超出ADC可测范围时编译报错。越界后立即刹车并锁存故障，不复位MCU、不自动恢复输出。

本配置要求用户选择字 `OV_CFG=1`，由 PWR 选择 PB4 功能，不选择硬件过压复位模式；初始化不修改 Flash 用户选择字。

## 上电 PD 固定电压协商

`BSP_PD_Init_Block()` 在电压ADC初始化后调用。`BSP/BSP_PD.h` 中的 `WANTED_VOLTAGE=20U`、`BSP_PD_FALLBACK_VOLTAGE=9U`、`BSP_PD_DEFAULT_VOLTAGE=5U` 均为整数伏特，按20 → 9 → 5 V依次尝试。实现仅协商PD2.0 SPR固定PDO：保存收到的全部原始能力对象，按电压寻找目标档位，跳过Battery、Variable和PPS/EPR APDO；请求电流取电源公布上限与3 A中较小者。Sink_Capabilities与请求优先级共用同一档位表，对外按5、9、20 V递增公布。

初始化最多用500 ms检测CC方向、2.5 s等待能力，期间可主动查询一次。缺档、Request发送失败、Reject/Wait、Accept或PS_RDY超时，以及实测电压未稳定，均继续较低档。收到WAIT时保留100 ms重试间隔；协议复位清除能力表时有界等待新能力，然后继续剩余低档。高档必须收到Accept、PS_RDY并通过实测确认；5 V允许无PD合同，只要实测稳定也可继续。

上电确认参数独立配置：`BSP_PD_VOLTAGE_TOLERANCE_PERCENT=20U`、`BSP_PD_VOLTAGE_STABLE_MS=20U`、`BSP_PD_VOLTAGE_WAIT_MS=5000U`，即每档最多等待5 s，确认连续20 ms处于目标±20%窗口。最终5 V也无法确认时不halt：仍返回、继续外设初始化和主循环日志，目标按5 V交给看门狗，`BSP_GetPDStartupReady()` 保持0。栅极使能接口检查此标志并拒绝打开输出；后续PD报文不能自动解除启动失败状态。成功时该标志为1，`BSP_GetPDTargetVoltage_mV()` 返回最终选定档位。

初始化后锁定已选电压，不提供动态调压或 PPS 接口。USBPD1 中断继续处理 GoodCRC、去重、软复位、Sink_Capabilities 以及拒绝角色交换；电源重新公布能力时仅重申已锁定的同一电压，不重新选择其他档位。电源自身 Hard Reset 或掉电仍可能使 VBUS 回到默认值，协议不能保证电源永远保持某个电压；重新插拔且改变 CC 方向需重新执行上电流程。

硬件使用 PA2/CC3、PA3/CC4 和 USBPD1，按 72 MHz HCLK 配置 BMC 发送/接收计数为 119/179。在 BrickDefender 之后关闭这两个引脚的调试复用。使用本板已有外接 CC 下拉，不新增内部 Rd 配置；按 RM 及例程使用 PWR bit10 使能 ISINK，避开厂商 `PWR_CTLR_ISINKEN` 宏使用 bit8 的错误。

USBPD 使用自身的收发缓冲搬运，不占 DMA1 通道。原始接收区覆盖硬件最大报文长度，消息通过 SOP、声明长度、角色、版本及 CRC32 校验后再处理。DMA 缓冲使用 `.bss.pd_dma`，链接脚本把它放在普通 BSS 前并断言地址位于 SRAM 前 4 KiB，所有收发起点均 4 字节对齐。

主循环无需增加 PD Service。PD 中断优先级为 `0xC0`，必须低于 SysTick，允许已有 1 ms 时基继续运行；PD 短延时及超时读取现有 SysTick，不调用原厂 `Delay_Us()` / `Delay_Ms()`。启动日志仍只写日志缓冲，并在阻塞初始化中调用 `LogService()` 提交 UART DMA；PD 中断不调用日志服务或 ADC。

PD 启动日志包含有效 CC 引脚、能力发现/查询、每个 PDO 的原始 HEX、固定档位的 mV/mA、Request RDO 和请求电流、GoodCRC/Accept/PS_RDY 结果、回退及超时原因。母线等待期间首次报告实测值，之后最多每 250 ms 报告一次，最后输出稳定值和锁定目标；所有格式化均在上电主循环上下文执行。

## Tk扫频上位机

工程内 `tools/power_monitor/power_monitor.py` 默认读取 `/dev/ttyACM0`、115200 baud。每次完整扫频将本轮重扫前的基准、±1/±2步电流与扫描结果配在同一张图中，自动保存PNG、CSV、JSON和串口原始日志。暂停只冻结显示，接收和存图继续；可查看历史、回放CuteCom日志。

```bash
python3 tools/power_monitor/power_monitor.py
```

依赖与使用方法见 [上位机说明](tools/power_monitor/README.md)。完整原因和曲线需要固件开启 `POWER_LOG_ANALYSIS=1`、`POWER_DEBUG_SCAN_ONLY=1`，当前默认已开启。不要同时使用其他程序读取同一串口。

## CLion 中调试

已添加工程专用的调试服务器 `WCH-LinkE CH32M030`，保存在 `.idea/debugServers/WCH_CH32M030.xml`。
在 CLion 工具栏选择现有的 `CH32M_40khzDriver` 运行配置，以及此调试服务器，设置断点后点击调试（Shift+F9）。
如果当前窗口尚未显示新服务器，重新打开工程以载入配置。

- 服务器：本机 `~/pub/OpenOCD/bin/openocd`，使用 `debug/wch-ch32m030.cfg`。
- 调试器：本机 `~/pub/RISC-V Embedded GCC15/bin/riscv32-wch-elf-gdb`。
- GDB 连接：`127.0.0.1:3333`；使用 WCH-LinkE 的 SDI 接口。
- 调试当前 CMake 配置生成的 ELF，文件更新后才下载；下载前后执行 `monitor reset halt`。
- 已启用 WCH `xw` 指令反汇编。普通 CMake 编译仍只生成文件；点击调试时才会连接、下载和复位芯片。
