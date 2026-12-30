# ODrive 移植方案：STM32F407VET6 核心板（8 MHz）

目标是用普通核心板学习 ODrive 的启动、FreeRTOS 调度和 SVPWM。用逻辑分析仪观察六路互补 PWM 和一路机械零度标记，全程不接功率板、电机和母线电源。

> **当前进度：`F407VE-Debug` 已加入三对互补 SVPWM，编译通过，待实板采集。** `Debug` / `Release` 仍用于 STM32F405RG。第 3.2 节起是后续接入 ODrive 功能的计划。

### 首次上板

1. 按[核心板原理图](STM32F407VET6_2026-12-30.pdf)设置 `BOOT0=0`，板上 Y2 为 8 MHz 晶振。接电源和 P1 调试口：1 脚 VTref、7 脚 PA13/SWDIO、9 脚 PA14/SWCLK、15 脚 NRST、4 脚 GND。D1 只表示供电。
2. 在 VS Code 执行 `CMake: Select Configure Preset`，选择 `STM32F407VE Debug / SVPWM`。按 `Ctrl+Shift+B` 后确认输出目录为 `out/F407VE-Debug`。
3. 选择 `ODrive: Launch (J-Link)` 并按 `F5`，停在 `main` 时再按 `F5` 继续。也可在第 2 节命令编译成功后执行 `cmake --build --preset F407VE-Debug --target flash`，该命令会写入片内 Flash 并复位运行。

| 观察项 | 正常运行 | 判据 |
| --- | --- | --- |
| D2：PA6，经 R13 接 LED | 常亮 | PLL 已切至 168 MHz，HAL 的 TIM14 延时已返回 |
| D3：PA7，经 R14 接 LED | 亮 500 ms，灭 500 ms | FreeRTOS 正在周期调度 `rtos_main()` |
| `debug_heartbeat` | 每秒约增加 2 | [学习板入口](../Firmware/Board/f407ve/main.c) 的任务计数，暂停 CPU 时停止 |

两灯均接 3.3 V，低电平点亮。若 D2 灭、D3 常亮，检查 `startup_failed()`；两灯均灭先确认已继续运行，再检查 `_Error_Handler()`、HSE 与 TIM14。若 D2 常亮但 D3 不闪，检查 SysTick 和调度器。断电重启后应自动恢复同样的灯态。

### 用逻辑分析仪观察 SVPWM

TIM1 的 CH1～CH3 和 CH1N～CH3N 输出三对 24 kHz 互补波形，死区为 500 ns。PE7 在自动扫描时每 360 ms 输出一次 1 ms 零度标记。接线、固定角度、触发方法与计入死区后的预期读数见[六路互补 SVPWM 与机械零度标记](STM32F407VET6六路互补SVPWM说明.md)。

## 1. 先确定硬件和内存边界

| 项目 | 现有 ODrive v3.6-56V | STM32F407VET6 学习板 |
| --- | --- | --- |
| CPU | Cortex-M4F，168 MHz | 复用 Cortex-M4F 硬浮点编译参数 |
| 时钟 | 8 MHz HSE 晶振 | 同频，沿用现有 PLL 参数 |
| Flash | 1 MiB，程序 768 KiB，参数 256 KiB | 512 KiB，首版全部给程序，参数仅存 RAM |
| RAM | 128 KiB SRAM + 64 KiB CCM | 保持分区，DMA 缓冲区放普通 SRAM |
| 板级外设 | 双轴驱动、采样、编码器、制动 | 调试、系统时基、D2/D3、TIM1 三相波形与零度标记 |

**为什么不能直接烧现有 BIN？** 本次 F405 Debug 的 BIN 为 376,464 字节（约 367.6 KiB），程序大小能放下，但 [原链接脚本](../Firmware/Board/v3/STM32F405RGTx_FLASH.ld) 和 [参数驱动](../Firmware/Drivers/STM32/stm32_nvm.c) 使用扇区 10、11，起址分别为 `0x080C0000`、`0x080E0000`。F407VE 的片内 Flash 到 `0x0807FFFF` 为止。启动时 `config_manager.start_load()` 就会调用 `NVM_init()` 扫描这两个地址，早于 `board_init()`，有越界访问风险。

学习板使用[独立链接脚本](../Firmware/Board/f407ve/STM32F407VETx_FLASH.ld)，从片内 Flash 直接启动，未预留自定义引导程序：

| 区域 | 起始地址 | 末地址（含） | 用途 |
| --- | --- | --- | --- |
| `FLASH` | `0x08000000` | `0x0807FFFF` | 512 KiB，含向量表、代码、常量和 `.data` 加载镜像 |
| `RAM` | `0x20000000` | `0x2001FFFF` | 128 KiB，放 `.data`、`.bss`、DMA 缓冲区和主栈 |
| `CCMRAM` | `0x10000000` | `0x1000FFFF` | 64 KiB，放 `.ccmram (NOLOAD)` 中的 `ucHeap` |

`_estack = 0x20020000`。`.noinit (NOLOAD)` 在 SRAM、避开 `.bss` 清零范围。当前 [FreeRTOSConfig.h](../Firmware/Board/v3/Inc/FreeRTOSConfig.h) 指定 65,536 字节应用堆，学习板的 `ucHeap` 恰好占满 CCM。任务栈也可能来自 CCM，不能把栈上的数组直接交给 DMA。

学习版不划分 Flash 参数区。即使把原驱动改为最后两个 128 KiB 扇区，也只剩 256 KiB 程序区，容不下当前参考镜像。需要持久化时应另做分区设计。

## 2. 增加独立构建目标

沿用 [CMake 编译与调试环境](CMake编译与调试.md)。平台变量 `ODRIVE_PLATFORM` 默认走原 F405 路径，学习板预设选择 `F407VE_CORE`。`ODRIVE_BOARD` 仅用于 v3 板型。

| 修改位置 | 学习板分支的改动 |
| --- | --- |
| [CMakePresets.json](../CMakePresets.json) | 新增同名 configure / build 预设 `F407VE-Debug`。配置预设继承 `base`，设置 `CMAKE_BUILD_TYPE=Debug`、`ODRIVE_PLATFORM=F407VE_CORE`、`ESW_DEBUG_DEVICE=STM32F407VE`，独立输出到 `out/F407VE-Debug/`。 |
| [根 CMakeLists.txt](../CMakeLists.txt) | 选择 `STM32F407xx`、`HSE_VALUE=8000000U` 和 512 KiB 链接脚本。保留 Cortex-M4F 硬浮点参数。使用工程的复位入口，无需工具链的 `crt0`。 |
| [Firmware/CMakeLists.txt](../Firmware/CMakeLists.txt) | 共用 HAL 时钟、TIM14、FreeRTOS 和 CMSIS-RTOS。学习版编入 `Board/f407ve` 的入口与 SVPWM 模块、ODrive 数学函数，不编入 v3 电机驱动、NVM、通信或 Fibre 接口生成器。 |
| [CMSIS 设备目录](../Firmware/ThirdParty/CMSIS/Device/ST/STM32F4xx/Include) | 补入 ST 的 `stm32f407xx.h`。复用 [v3 启动汇编](../Firmware/Board/v3/startup_stm32f405xx.s)，F407 分支补上 ETH、ETH_WKUP 和 DCMI 中断向量，跳过 v3 的 DFU 和复位检查。 |

**注意 VS Code 预设选择。** [tasks.json](../.vscode/tasks.json) 使用 `${command:cmake.activeConfigurePresetName}`，区分构建类型同为 `Debug` 的两个预设。[launch.json](../.vscode/launch.json) 继续从当前 CMake 缓存读取设备名和 ELF 路径。

在仓库根目录执行以下命令。最后一条只预览烧录命令，**不访问硬件**。

```powershell
cmake --preset F407VE-Debug
cmake --build --preset F407VE-Debug --target firmware
cmake --build --preset F407VE-Debug --target flash -- -n -v
```

核对 `out/F407VE-Debug/bin/ODriveFirmware.map` 的三个内存区和 `ucHeap` 地址、`compile_commands.json` 中的芯片宏，以及预览命令中的 `-Device STM32F407VE` 和工作目录。F407 的实际占用以新 MAP 为准。

## 3. 第一次上电：只运行系统和 FreeRTOS

J-Link 使用 SWD、1000 kHz，调试文件为 `out/F407VE-Debug/bin/ODriveFirmware.elf`。

### 3.1 启动顺序与断点

固件入口为 [Board/f407ve/main.c](../Firmware/Board/f407ve/main.c)。[Board/v3/Src/main.c](../Firmware/Board/v3/Src/main.c) 提供时钟函数和 HAL 时基回调。原 [MotorControl/main.cpp](../Firmware/MotorControl/main.cpp) 只参与 v3 构建。

```mermaid
flowchart TD
    reset[Reset_Handler] --> init[SystemInit 与 RAM 初始化]
    init --> ctor[__libc_init_array]
    ctor --> main[main：HAL 初始化，两灯预置熄灭]
    main --> clock[SystemClock_Config：HSE + PLL]
    clock --> ready[检查主频和 TIM14 延时，点亮 D2]
    ready --> os[创建心跳任务，启动 osKernelStart]
    os --> pwm[svpwm_start：生成比较值并启动 TIM1]
    pwm --> task[rtos_main：计数并翻转 D3]
    task --> delay[延时至下一次 500 ms 周期]
    delay --> task
```

| 断点或观察位置 | 学习板实现与通过条件 |
| --- | --- |
| `Reset_Handler` → `main` | 初始 MSP 为 `0x20020000`，向量表在 `0x08000000`。F407 启动阶段不依赖 `_reboot_cookie`。 |
| `SystemClock_Config()` 返回处 | `HSE_VALUE=8000000`、`RCC_HSE_ON`，PLL 的 M/N/P/Q 为 4/168/2/7。`8 ÷ 4 × 168 = 336 MHz`，分频得到 SYSCLK/HCLK 168 MHz、USB 48 MHz；PCLK1 42 MHz、PCLK2 84 MHz。检查 `SystemCoreClock == 168000000`，RCC 时钟源已切到 PLL。 |
| `HAL_Delay(2)` 返回处 | `uwTick` 递增，随后 PA6 拉低。检查 PB12 未配置为驱动使能输出，TIM1、TIM8 未启动。 |
| `osKernelStart()` → `rtos_main()` | `debug_heartbeat` 每次递增 1，PA7 翻转一次。用 `vTaskDelayUntil()` 保持 500 ms 周期。 |

**区分两个时基。** HAL 的 1 ms 时基来自 TIM14，FreeRTOS 的 1 kHz 节拍来自 SysTick。原 [中断文件](../Firmware/Board/v3/Src/stm32f4xx_it.c) 的 `TIM8_TRG_COM_TIM14_IRQHandler()` 会依次处理 `htim8`、`htim14`。学习板未初始化 TIM8，该共享中断只分发给 `htim14`，保留 `HAL_TIM_PeriodElapsedCallback()` 对 `HAL_IncTick()` 的调用。SysTick 继续调用 `osSystickHandler()`，保留 FreeRTOS 的 SVC、PendSV 映射。

### 3.2 后续接入 ODrive 对象时的隔离要求

第一步通过选择源码排除了以下路径。将来接入 [MotorControl/main.cpp](../Firmware/MotorControl/main.cpp) 时，需先扩展 [stm32_system.h](../Firmware/Drivers/STM32/stm32_system.h) 的芯片分支，并确保 `main`、`ucHeap` 和各中断处理函数只定义一次。

1. **参数只在 RAM 生效。** 按 [stm32_nvm.h](../Firmware/Drivers/STM32/stm32_nvm.h) 实现学习板空后端：`NVM_init()` 返回非零，读写容量返回 0，读、写、提交和擦除均返回失败。这样 [ConfigManager](../Firmware/MotorControl/nvm_config.hpp) 会进入默认配置路径。`config_clear_all()` 后、`config_apply_all()` 前应用学习板默认值，关闭 UART、CAN、I²C 和制动，仅在相应实验中启用指定接口。检查配置应用结果。
2. **拦截保存和擦除入口。** 原 `save_configuration()` 和 `erase_configuration()` 含复位逻辑，仅让底层写失败仍可能重启。学习版保存直接返回 `false`，擦除直接返回；通信端明确提示不支持持久化。复位后参数恢复默认值。
3. **限制引脚初始化。** 原 `board_init()` 会拉高 `PB12/EN_GATE`，之后 `main()` 又会遍历 GPIO 模式。学习版同时替换这两处的引脚配置，仅允许本次实验使用的引脚；不要直接复用整套 `MX_GPIO_Init()`。关闭 `TIM8_UP_TIM13_IRQn` 及借用 `OTG_HS_IRQn` 的控制环中断，保留 TIM14 时基。
4. **精简启动任务。** 跳过 `start_general_purpose_adc()`、`pwm0_input.init()`、电机与编码器 `setup()`、`start_adc_pwm()`、模拟量线程、等待电流就绪及 `axes[i].start_thread()`。没有控制环时，[Axis::wait_for_control_iteration()](../Firmware/MotorControl/axis.cpp) 会等待缺失的信号，不适合直接运行原状态机。
5. **检查异常与空闲钩子。** 学习版 `vApplicationIdleHook()` 只统计有效任务和运行时间，不读取未创建或已删除的任务句柄。栈溢出及故障处理不得依赖未初始化的电机对象或定时器。保留故障断点，记录堆栈中的 PC、`SCB->CFSR` 和 `SCB->HFSR`。

## 4. 通信实验：先串口，再按需接 USB 或 CAN

以下是原 v3.6 的 MCU 引脚映射。核心板的排针、板载按键和 USB 插座接法需按实板原理图核对，尤其确认 PA0 没有外部信号冲突。

| 接口 | MCU 端 | 外部连接与用途 |
| --- | --- | --- |
| UART4 | PA0/TX、PA1/RX，AF8 | 接 3.3 V USB 转串口模块的 RX、TX，双方共地。115200、8N1、无流控。 |
| USB OTG FS | PA11/DM、PA12/DP，AF10 | 需要直连 MCU 的 USB 数据口；只接到 USB 转串口芯片的插座不能测试原生 USB。 |
| CAN1 | PB8/RX、PB9/TX，AF9 | 通过外接 CAN 收发器和另一节点通信。总线两端各 120 Ω，原工程默认 250 kbit/s。 |

### 4.1 用 UART4 跟踪一条读取请求

1. 将 `enable_uart_a` 设为 `true`，`uart_a_baudrate` 设为 `115200`，`uart0_protocol` 选 ASCII；关闭其他串口、CAN 和 I²C。打开 GPIOA、DMA1 时钟，配置引脚复用。调用 `MX_UART4_Init()` 前给 `huart4.Init.BaudRate` 赋值，保留 [usart.c](../Firmware/Board/v3/Src/usart.c) 的 DMA1 Stream2 RX 循环接收、Stream4 TX 及相关中断。
2. 在创建 `uart_event_queue` 后，由 `rtos_main()` 启动 UART 服务。原 [init_communication()](../Firmware/communication/communication.cpp) 无条件启动 USB 服务，需按实验开关控制。未启用的端口也要关闭对应的 `_write()` 标准输出转发。
3. **补上 UART 轮询。** 原 `uart_poll()` 在 `ODrive::control_loop_cb()` 中调用。停用电机中断后，新增周期任务用 `vTaskDelayUntil()` 每 1 ms 调用一次 [uart_poll()](../Firmware/communication/interface_uart.cpp)，由它唤醒串口线程处理 DMA 数据。不要为收串口数据而启动电机控制环。
4. 在 [AsciiProtocol::process_line()](../Firmware/communication/ascii_protocol.cpp) 中限制学习版命令，仅允许设备信息与选定只读属性。用串口终端逐行发送以下内容，每行以 LF 结束：

```text
i
r fw_version_major
r config.uart_a_baudrate
```

预期依次看到设备信息和序列号、固件主版本号、`115200`。若当前仓库没有匹配固件标签，主版本号为 `0` 也有效。建议在 `uart_server_thread`、`AsciiProtocol::process_line()`、`cmd_read_property()`、`HAL_UART_TxCpltCallback()` 分别停一次，跟踪请求从 DMA 到属性查找再到返回的过程。

### 4.2 可选接口

- **USB：** 确认 48 MHz 时钟、GPIOA 时钟、`OTG_FS_IRQHandler()` 和事件队列已就绪，再配套开启 `MX_USB_DEVICE_Init()` 和 `start_usb_server()`。先通过 CDC 重复串口实验。[interface_usb.cpp](../Firmware/communication/interface_usb.cpp) 还会启动原生 Fibre 端点；首版关闭该端点的请求处理，ASCII 的只读限制不会自动覆盖 Fibre。
- **CAN：** 先用内部回环检查过滤器和收发，再接收发器。学习版从只收报文、记录 ID 和数据开始，不接入电机命令分发。对照 [ODriveCAN](../Firmware/communication/can/odrive_can.cpp) 查看位时序和报文处理路径。

## 5. 不接电机的算法练习

在学习任务中创建独立的 `TrapezoidalTrajectory` 对象，调用 [trapTraj.cpp](../Firmware/MotorControl/trapTraj.cpp) 的 `planTrapezoidal(3.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f)`。参数依次为目标位置、初始位置、初速度、最大速度、加速度、减速度。将 `eval()` 的结果保存到调试器可观察的数组中，不需要真实等待或启动轴线程。

预期 `Ta_ = 1 s`、`Tv_ = 2 s`、`Td_ = 1 s`、`Tf_ = 4 s`。在 `eval()` 返回处检查：

| 采样时间（s） | 位置 `Y`（圈） | 速度 `Yd`（圈/s） | 加速度 `Ydd`（圈/s²） |
| ---: | ---: | ---: | ---: |
| 0.5 | 0.125 | 0.5 | 1 |
| 2.0 | 1.5 | 1 | 0 |
| 3.5 | 2.875 | 0.5 | -1 |
| 4.0 | 3 | 0 | 0 |

把目标位置改成 `0.25f`，保持其余参数不变。此时速度来不及达到上限，`Tv_` 应为 0，峰值速度为 0.5 圈/s，总时间为 1 s。用这两个例子对照源码中的梯形和三角形分支。

## 6. 验收与排查

| 检查点 | 通过条件 | 未通过时先查 |
| --- | --- | --- |
| 构建隔离 | F407 独立构建，原 `Debug`、`Release` 仍可分别构建 | CMake 缓存、设备宏、启动文件、链接脚本、VS Code 实际调用的预设 |
| 冷启动 | 断电重启后 D2 常亮、D3 闪烁，连续运行 60 秒无异常复位 | BOOT0、供电、时钟源、TIM14 和 SysTick 中断 |
| 时基 | `uwTick` 和任务计数均递增 | 前者查 TIM14 共享中断，后者查 SysTick、调度器、任务句柄和 CCM 堆 |
| SVPWM | 三对 24 kHz 互补输出，两次换向均有 500 ns 死区；零度标记间隔 360 ms | 检查 J2 引脚、TIM1 的 `CCER`、`BDTR` 和 `svpwm_fixed_angle_deg` |
| 后续：串口 | 连续读取 10 次波特率均返回 `115200` | 若 RX DMA 的 `NDTR` 不变，查接线和 AF8；若变化但无应答，查 `uart_poll()`、队列、换行符和 TX 中断 |
| 后续：轨迹算法 | 两组轨迹均符合第 5 节，浮点比较容差可取 `1e-5` | `Xf`、`Xi` 参数顺序，时间单位是否为秒 |
