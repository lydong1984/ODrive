# ODrive 功能详细描述文档

**01 · [文档目录](00_文档简述目录.md)**

本文分析当前仓库 `master` 分支的提交 `3a2e4dd1`。仓库面向 **ODrive v3.x 双轴驱动板**，最新一条[发布记录](../../CHANGELOG.md)为 `0.5.6`。根据[仓库说明](../../README.md)，这套固件已停止活跃开发，本文不适用于 Pro、S1、Micro 等新一代产品。下文的默认值来自源码，时序由定时器配置推算，均非特定设备的实测值。

ODrive 接收位置、速度或转矩目标，在板上完成轨迹计算、反馈估计、磁场定向控制（FOC）和三相 PWM 输出。两轴可以独立选择工作状态和控制模式，也可以交叉使用编码器；两轴共用直流母线、制动电阻和实时计算资源，系统级故障会同时影响两轴。

| 阅读目的 | 对应章节 |
| --- | --- |
| 理解代码分层、上电过程和中断时序 | [1. 工程框架](#architecture) · [2. 启动与实时调度](#runtime) |
| 了解校准、反馈和运动控制 | [3. 轴状态机](#axis) · [4. 反馈与校准](#feedback) · [5. 控制链](#control) |
| 对接上位机、CAN 或外部信号 | [6. 通信与输入](#interfaces) · [7. 配置与诊断](#config) |
| 分析停机原因、验证功能或修改固件 | [8. 保护与制动](#safety) · [9. 典型工作流程](#workflows) · [10. 构建与测试](#development) |

<a id="architecture"></a>

## 1. 工程框架

### 1.1 仓库分工

| 位置 | 功能与阅读入口 |
| --- | --- |
| [Firmware/Board/v3](../../Firmware/Board/v3/) | STM32F405 板级实现。`board.cpp` 将定时器、ADC、栅极驱动器和编码器绑定到两条轴，`Inc/`、`Src/` 保存外设定义及初始化代码。 |
| [Firmware/Drivers](../../Firmware/Drivers/) · [Firmware/ThirdParty](../../Firmware/ThirdParty/) | MCU 外设、DRV8301 等硬件驱动，以及 CMSIS、HAL、FreeRTOS 和 USB 设备库。 |
| [Firmware/MotorControl](../../Firmware/MotorControl/) | `main.cpp` 负责整机启动与周期调度，`axis.cpp` 组织单轴动作，`controller.cpp`、`motor.cpp`、`foc.cpp` 依次处理运动目标、转矩分配与逆变器控制。 |
| [Firmware/communication](../../Firmware/communication/) · [Firmware/fibre-cpp](../../Firmware/fibre-cpp/) | USB、UART、CAN 接入，ASCII 命令解析，以及 Fibre 对象访问与传输实现。I²C 仅保留入口。 |
| [Firmware/odrive-interface.yaml](../../Firmware/odrive-interface.yaml) · [tools/fibre-tools](../../tools/fibre-tools/) | 定义对外对象、属性、方法、枚举和错误位；生成接口头文件、端点和语言绑定所需的枚举。 |
| [tools](../../tools/) | `odrivetool` 命令行、Python 库、配置备份、固件升级、CAN 示例、DBC 和硬件测试工具。 |
| [GUI](../../GUI/) · [Arduino](../../Arduino/) | Vue/Electron 界面、Python 服务端及浏览器 Fibre 示例；Arduino 串口库和 I²C 示例。 |
| [analysis](../../analysis/) · [docs](../) | 电机与运动仿真、热敏电阻和齿槽转矩分析脚本；硬件、协议、控制原理及开发文档。 |

### 1.2 对象和数据流

固件内的整机对象为 `odrv`，Python 交互环境通常把第一台设备命名为 `odrv0`。下文用 `axis` 代指 `odrv0.axis0` 或 `odrv0.axis1`。例如 `axis.controller.input_pos` 是主机写入的位置目标，`axis.encoder.pos_estimate` 是该轴编码器估算的位置。

```mermaid
flowchart LR
    Host[上位机或外部控制器] --> Comm[USB / UART / CAN]
    Comm --> State[Axis 状态机]
    Comm --> Target[输入目标与模式]
    Pins[Step/Dir、PWM、模拟量] --> Target
    State -->|选择反馈源和控制律| Drive[Motor 与 FOC]
    Target --> Ctrl[输入处理、位置环、速度环]
    Ctrl -->|转矩| Drive
    Drive -->|三相 PWM| Power[功率级与电机]
    Power -->|相电流| Drive
    Power --> Sense[编码器或无感估计器]
    Sense -->|位置或速度| Ctrl
    Sense -->|电角度与电角速度| Drive
    Bus[母线电压、电流与温度监测] -->|限流或关断| Drive
```

每个 `Axis` 关联一套 `Motor`、`Encoder`、`Controller`、无感估计器、梯形轨迹规划器、最小/最大限位和机械抱闸。`Axis` 在进入开环、校准或闭环时切换数据来源。实际装配见 [board.cpp](../../Firmware/Board/v3/board.cpp)，信号连接见 [axis.cpp](../../Firmware/MotorControl/axis.cpp)。

组件通过 [InputPort / OutputPort](../../Firmware/MotorControl/component.hpp) 传递数据。控制周期开始时，调度器对输出端口调用 `reset()` 增加数据年龄；生产者写入后年龄归零。`present()` 只接受本周期数据，`previous()` 读取上一周期数据，`any()` 可取最近保存的值。因此，主机能读到某个历史值，并不能证明当前控制周期取得了有效反馈。

<a id="runtime"></a>

## 2. 启动与实时调度

### 2.1 从上电到待机

入口为 [main.cpp](../../Firmware/MotorControl/main.cpp) 的 `main()` 和 `rtos_main()`。

1. `system_init()` 初始化 HAL 和系统时钟，检查 OTP 中的板型、次版本和电压等级；空白 OTP 使用固件内置的板型信息。板型校验不通过时，程序停在初始化阶段。
2. 读取非易失存储器（NVM）并应用整机、CAN 和各轴配置。读取、完整性校验或应用失败时，`config_clear_all()` 恢复 RAM 默认配置，再重新应用。
3. `board_init()` 配置 GPIO、DMA、ADC、定时器、SPI 和已启用的通信外设；随后按配置设置引脚复用，创建启动任务并运行 RTOS。
4. `rtos_main()` 启动 USB、通用 ADC、通信和 PWM 输入，初始化绝对编码器片选、栅极驱动器及编码器，再启动同步采样、PWM 定时器和模拟输入任务。
5. 启动任务最多等待约 2 秒，让两轴电流采样零偏收敛。之后分别创建轴线程，设置固件内部标志 `odrv.system_stats_.fully_booted` 并退出。该标志只表示启动流程结束，不能替代电机校准或编码器就绪判断。
6. 两轴分别处理 `STARTUP_SEQUENCE`。默认自动校准、回零及自动闭环选项均关闭，最终进入 `IDLE`。启动 PWM 定时器不等于使能电机功率输出。

### 2.2 硬件资源与执行频率

| 资源 | 轴 0 / M0 | 轴 1 / M1 |
| --- | --- | --- |
| 电机 PWM | TIM1 | TIM8 |
| 增量编码器计数 | TIM3 | TIM4 |
| B、C 相电流 | ADC2、ADC3 注入转换 | ADC2、ADC3 常规转换 |
| 栅极驱动与采样放大 | M0 DRV8301 | M1 DRV8301 |
| 共享资源 | 两轴共用 ADC1 母线电压采样、SPI3 仲裁器和直流母线 | TIM8 更新中断统一触发两轴控制 |

按 [main.h](../../Firmware/Board/v3/Inc/main.h) 和 [board.h](../../Firmware/Board/v3/Inc/board.h) 的定义，中心对齐 PWM 的计数器时钟为 168 MHz，周期参数为 3500，重复计数器 `RCR = 2`：

- PWM 载波频率：`168 MHz / (2 × 3500) = 24 kHz`。
- 电流采样与控制循环频率：`24 kHz / (RCR + 1) = 8 kHz`，每周期 `125 µs`，两轴都在此周期内更新。
- [FreeRTOS 系统节拍](../../Firmware/Board/v3/Inc/FreeRTOSConfig.h)为 1 kHz，服务线程延时和调度。闭环计算由硬件中断触发，通信报文周期也可独立设置。

### 2.3 一个控制周期内发生什么

| 顺序 | 入口 | 主要动作 |
| --- | --- | --- |
| 1 | `TIM8_UP_TIM13_IRQHandler()` | 检查计数方向与更新事件；在指定半周期调用 `sampling_cb()`，两轴编码器执行 `sample_now()`，随后软件触发控制中断。 |
| 2 | `ControlLoop_IRQHandler()` | 读取母线电压和两相电流，用 `Ia = −Ib − Ic` 重构第三相；补偿两路定时器的时间偏移，分别执行 `current_meas_cb()`。 |
| 3 | `ODrive::control_loop_cb()` | 更新端口数据年龄，轮询 UART、采集示波器数据，更新限位，执行轴检查和看门狗检查。 |
| 4 | 两轴反馈更新 | 先更新两轴温度和编码器，再逐轴执行无感估计、运动控制、开环控制、`Motor::update()` 和 FOC 输入更新。先更新两套编码器可保证跨轴反馈来自同一周期。 |
| 5 | 线程通知与输出 | 通知轴线程，更新错误指示；控制中断再次取样供 `dc_calib_cb()` 估计电流零偏，由 `pwm_update_cb()` 请求控制律计算并写入 PWM 比较值。 |
| 6 | 时间检查 | 用定时器时间戳检查期间是否恰好发生一次更新。ADC 时序异常、定时器漏更新或控制超时会触发两轴保护。 |

板级代码把 `ControlLoop_IRQHandler` 映射到 `OTG_HS_IRQHandler`，由软件触发；实际 USB FS 业务使用 `OTG_FS_IRQHandler`。追踪实时控制时应从 [board.cpp](../../Firmware/Board/v3/board.cpp) 查找这两个入口，不能仅根据中断向量名判断用途。

<a id="axis"></a>

## 3. 轴状态机

### 3.1 请求、执行和退出

主机写 `axis.requested_state` 提交请求，读 `axis.current_state` 观察正在执行的动作。[Axis::run_state_machine_loop()](../../Firmware/MotorControl/axis.cpp) 把请求展开为任务队列，将请求字段清回 `UNDEFINED`，用队首表示当前状态。动作成功则推进队列，失败则清空队列并返回 `IDLE`。持续闭环会等待新请求或功率级解除使能。

下表使用 [AxisState 枚举](../../tools/odrive/enums.py) 的短名称，数值也可用于 CAN 的状态请求。

| 值 | 状态 | 进入条件与执行结果 |
| --- | --- | --- |
| 0 | `UNDEFINED` | 没有待处理请求或队列结束标记。主动退出闭环应请求 `IDLE`。 |
| 1 | `IDLE` | 等待新请求，记录驱动器故障、控制机械抱闸，并周期性尝试初始化栅极驱动器。 |
| 2 | `STARTUP_SEQUENCE` | 根据 `axis.config.startup_*` 生成启动队列。 |
| 3 | `FULL_CALIBRATION_SEQUENCE` | 组合电机和编码器校准动作，完成后待机。 |
| 4 | `MOTOR_CALIBRATION` | 按电机类型测量电阻、电感或跳过测量，更新电流环增益和校准状态。 |
| 6 | `ENCODER_INDEX_SEARCH` | 电机已校准；通过开环转动寻找增量编码器 Z 相参考点。 |
| 7 | `ENCODER_OFFSET_CALIBRATION` | 电机已校准，且必要的索引或霍尔极性已确认；扫描转子以确定方向和电角度偏移。 |
| 8 | `CLOSED_LOOP_CONTROL` | 要求电机已校准；有感模式还要求已知方向。连接反馈和控制通路，尝试使能电机。缺少有效反馈仍可能退出。 |
| 9 | `LOCKIN_SPIN` | 电机已校准且方向已知，按 `general_lockin` 配置开环升流、加速并转动。 |
| 10 | `ENCODER_DIR_FIND` | 电机已校准；转动并辨别编码器方向，成功后重新应用编码器配置。 |
| 11 | `HOMING` | 需要启用最小限位并能完成闭环运动；确定机械零点。 |
| 12 | `ENCODER_HALL_POLARITY_CALIBRATION` | 电机已校准；识别霍尔极性，检查状态组合。 |
| 13 | `ENCODER_HALL_PHASE_CALIBRATION` | 电机已校准且霍尔极性有效；测量各霍尔边沿的电角度。 |

两类组合请求的执行顺序不同，方括号表示条件步骤：

```text
启动序列： [电机校准] → [索引搜索] → [偏移校准] → [回零] → [闭环] → 待机
完整校准： 电机校准 → [霍尔极性校准] → [索引搜索] → 偏移校准 → 待机
```

启动序列的索引搜索同时要求 `startup_encoder_index_search` 和 `encoder.config.use_index`。完整校准根据编码器模式和 `use_index` 选择中间步骤，未包含霍尔相位校准、机械回零、齿槽补偿校准和保存配置。启动队列若进入持续闭环，后面的待机要等闭环退出才执行。

**完成判据**：`IDLE` 可能表示成功、失败或任务尚未开始。主机应跟踪请求后的状态变化，设置等待超时，并检查错误位及任务对应的 `motor.is_calibrated`、`encoder.is_ready`、`encoder.index_found` 或 `is_homed`。闭环运行还应检查 `motor.is_armed`。

### 3.2 机械回零

状态机在调用 `Axis::run_homing()` 前保存控制模式与输入模式，结束后恢复。实际运动分为两段：

1. 速度控制配合 `VEL_RAMP`，目标速度为 `−controller.config.homing_speed`，等待 `min_endstop` 有效。未启用最小限位时报告 `HOMING_WITHOUT_ENDSTOP`。
2. 停止第一段闭环，读取本轴位置，切换到位置控制和 `TRAP_TRAJ`，以“触发时读取的位置 + `min_endstop.config.offset`”为目标。轨迹完成后将本轴和另选的负载编码器线性计数清零，重置设定值并置 `is_homed`。

索引搜索确定编码器参考点，偏移校准建立换相关系，机械回零确定机构坐标原点。三者解决不同问题。回零期间常规的最小、最大限位触发检查均被排除；该流程依赖最小限位输入、正确运动方向和足够行程，不能把另一端的软件限位当作回零失败的后备保护。

<a id="feedback"></a>

## 4. 反馈与校准

### 4.1 编码器与位置估计

[encoder.cpp](../../Firmware/MotorControl/encoder.cpp) 把各类传感器读数转换成计数增量，更新累计计数 `shadow_count` 和单圈计数 `count_in_cpr`。锁相环（PLL）根据预测位置和测量位置的偏差修正位置、速度，再用 `cpr` 换算为机械圈数和转速。

| 模式 | 信号处理 | 配置与限制 |
| --- | --- | --- |
| `INCREMENTAL` | 定时器读取 A/B 正交计数，可用 Z 相确定参考点 | `cpr` 是每机械圈解码后的计数。若规格给的是每通道每转线数，四倍频时乘 4；不要把已经四倍频的计数再乘 4。 |
| `HALL` | 三路数字输入经极性修正、合法状态解码后转换为电角度扇区 | 常用 `cpr = 6 × pole_pairs`；需要有效的极性校准，边沿相位可进一步校准。 |
| `SINCOS` | 两路模拟输入去中心偏置后通过 `atan2` 求相位 | 本版按每个正余弦周期 6283 个虚拟计数处理，检查输入引脚和信号周期。 |
| `SPI_ABS_AMS`、`SPI_ABS_CUI`、`SPI_ABS_RLS`、`SPI_ABS_MA732` | 经 SPI 仲裁器启动异步传输，按对应格式解析角度 | 需匹配片选、帧格式和分辨率。更新持续缺失会触发 `ABS_SPI_COM_FAIL`。 |

`SPI_ABS_AEAT` 虽出现在枚举和采样分支中，但本提交的 SPI 接收解析没有对应分支，会进入 `UNSUPPORTED_ENCODER_MODE`。选型时应同时核对[编码器说明](../encoders.rst)和接收实现。

编码器在就绪后用 `phase_offset`、`phase_offset_float`、插值计数、方向和极对数计算换相电角度。电角速度约为 `2π × vel_estimate × pole_pairs × direction`，单位为电气 rad/s。机械速度 `vel_estimate` 的单位为 turn/s，换成 rpm 需乘 60。

### 4.2 电机参数与换相校准

- [电机校准](../../Firmware/MotorControl/motor.cpp)：`HIGH_CURRENT` 与 `ACIM` 先施加受限激励测量相电阻，再根据电流变化估计相电感。`calibration_current` 和 `resistance_calib_max_voltage` 限定激励；电阻异常、三相不平衡或电感超出代码允许的 `2–4000 µH` 范围会导致失败。`GIMBAL` 跳过这两项测量。
- 编码器偏移校准：开环正反向扫描，比较实际计数变化和由 `cpr`、`pole_pairs`、扫描电角度推算的变化，求出方向及偏移。无运动响应检查接线与负载；`CPR_POLEPAIRS_MISMATCH` 优先核对计数定义、极对数和扫描时是否受阻。
- 标定复用：`motor.config.pre_calibrated` 与 `encoder.config.pre_calibrated` 分别表示可复用的参数。普通永磁电机使用增量编码器时，未找到索引就不能靠设置预校准标志恢复断电丢失的换相基准。更换传感器、调整安装角度或改变相线后需重新确认标定。

### 4.3 负载编码器、无感与感应电机

| 路径 | 外环反馈 | 换相角来源 |
| --- | --- | --- |
| 默认有感 | `controller.config.load_encoder_axis` 默认等于本轴号 | 本轴编码器 |
| 独立负载编码器 | 选择另一轴的编码器供位置环、速度环使用；主机应读取相同来源比较跟随误差 | 本轴电机编码器仍负责换相 |
| 永磁电机无感 | `axis.config.enable_sensorless_mode` 启用后先按 `sensorless_ramp` 开环加速，再切到估计速度；位置输入端口断开 | [无感估计器](../../Firmware/MotorControl/sensorless_estimator.cpp)利用相电流、输出电压、电阻、电感和永磁磁链估计电角度，并以 PLL 估速 |
| 交流感应电机 `ACIM` | 根据所选反馈源取得转子运动信息 | [感应电机估计器](../../Firmware/MotorControl/acim_estimator.cpp)根据励磁和转矩电流估算转子磁链与转差，得到定子磁场角度和角速度 |

无感模式切换时把开环末端电角速度换算为机械速度，作为闭环初始设定值。它不提供机械绝对位置，不能按普通编码器模式执行位置保持或机械回零。负载编码器选择也不等于双轴跟随：前者更换反馈源，后者通过 `MIRROR` 产生目标。

<a id="control"></a>

## 5. 控制链

`axis.requested_state` 决定轴正在执行什么动作；`axis.controller.config.control_mode` 决定闭环控制哪个物理量；`input_mode` 决定如何把输入加工为内部设定值。例如，点到点运动需要轴处于 `CLOSED_LOOP_CONTROL`，控制模式为 `POSITION_CONTROL`，输入模式为 `TRAP_TRAJ`。

### 5.1 控制模式与输入模式

| `control_mode` | 主输入 | 直通模式下的控制行为 |
| --- | --- | --- |
| `TORQUE_CONTROL`（1） | `input_torque`，N·m | 直接给出转矩目标，可根据速度限制允许转矩，仍受电流、温度等限制。 |
| `VELOCITY_CONTROL`（2） | `input_vel`，turn/s | 速度 PI 输出转矩，`input_torque` 用作转矩前馈。 |
| `POSITION_CONTROL`（3） | `input_pos`，turn | 位置 P 环产生速度修正，再通过速度 PI 和内环执行；允许速度、转矩前馈。 |

`VOLTAGE_CONTROL`（0）为保留枚举。[接口定义](../../Firmware/odrive-interface.yaml)明确说明电压型 FOC 由 `motor.config.motor_type = GIMBAL` 选择。普通永磁电机通常走 `HIGH_CURRENT` 电流环路径。

| `input_mode` | 处理方式 | 相关参数或限制 |
| --- | --- | --- |
| `INACTIVE`（0） | 不刷新内部设定值 | 可能保留原目标，不能用作停机指令。 |
| `PASSTHROUGH`（1） | 位置、速度和转矩输入直接送入对应设定值 | 默认模式，目标跳变会直接传给控制器。 |
| `VEL_RAMP`（2） | 按 `vel_ramp_rate` 限制每周期速度变化 | 可用 `inertia` 将加速度换算成前馈转矩。 |
| `POS_FILTER`（3） | 用二阶跟踪滤波器平滑离散位置指令 | `input_filter_bandwidth` 决定响应速度，输出位置、速度及加速度前馈。 |
| `MIX_CHANNELS`（4） | 本版未实现 | [Controller::update()](../../Firmware/MotorControl/controller.cpp) 会进入 `INVALID_INPUT_MODE` 分支。 |
| `TRAP_TRAJ`（5） | 由新位置目标触发轨迹规划 | 使用 `axis.trap_traj.config` 下的速度、加速度及减速度限制。 |
| `TORQUE_RAMP`（6） | 按 `torque_ramp_rate` 限制每周期转矩变化 | 斜率单位为 N·m/s。 |
| `MIRROR`（7） | 从 `axis_to_mirror` 读取位置、速度及转矩输出 | `mirror_ratio` 缩放位置和速度，`torque_mirror_ratio` 缩放转矩。源轴当周期输出须有效。 |
| `TUNING`（8） | 在输入偏置上叠加周期激励 | `controller.autotuning` 设置频率及各通道幅值，供响应测试。 |

双轴镜像有执行顺序约束：每周期先清除两轴输出的新鲜度，再先后运行轴 0 和轴 1 的控制器。镜像分支即使转矩比例为零也会读取源轴本周期的 `torque_output_`。因此应优先让轴 1 跟随轴 0；反向配置可能因轴 1 尚未产生当周期转矩而报 `INVALID_ESTIMATE`。

### 5.2 位置规划与到位判断

[梯形规划器](../../Firmware/MotorControl/trapTraj.cpp) 以当前 `pos_setpoint`、`vel_setpoint` 为起点，按目标位移和制动距离确定运动方向。行程足够时采用加速、匀速、减速三段；短行程达不到巡航速度时采用三角速度曲线。运动中更新 `input_pos` 会从当前规划状态重新计算，不要求先停止。

每周期 `eval()` 输出位置、速度、加速度。加速度乘 `controller.config.inertia` 得到前馈转矩。规划结束后，控制器锁定最终位置，将速度和前馈转矩设为零，并置 `controller.trajectory_done`。该标志只表示规划时间已结束。判断机构到位还应检查实际位置误差和速度是否在允许范围内持续足够长时间，且无故障。

`trap_traj.config.vel_limit` 限制规划速度，`controller.config.vel_limit` 限制外环速度。后者需要为跟随误差修正留出余量。开启 `circular_setpoints` 后，位置环按 `circular_setpoint_range` 折算环形误差，适合连续旋转场景；若要求准确执行指定圈数，应使用线性位置坐标。

### 5.3 从位置误差到电流目标

以下是有感永磁电机在位置模式下的简化计算，省略增益调度、限幅和补偿。速度模式从第二行进入，转矩模式直接给出转矩需求。

```text
目标速度 = 速度前馈 + pos_gain × (目标位置 − 反馈位置)
速度误差 = 目标速度 − 反馈速度
需求转矩 = 转矩前馈 + vel_gain × 速度误差 + 速度积分项
目标 Iq  = direction × 限幅后的需求转矩 / torque_constant
```

`controller.torque_setpoint` 表示输入处理后的转矩设定值，最终输出还可能叠加速度环修正和齿槽补偿。`Motor::max_available_torque()` 对永磁电机取 `torque_lim` 与 `effective_current_lim × torque_constant` 的较小值。速度积分项受 `vel_integrator_limit` 约束，转矩饱和时按周期衰减，降低积分累积造成的超调。

`Motor::update()` 先分配 d 轴励磁电流，再按 `Id² + Iq² ≤ 有效电流上限²` 限制 q 轴转矩电流。`ACIM` 还考虑转子磁链，可以启用自动励磁。`R_wL_FF_enable` 和 `bEMF_FF_enable` 分别控制电阻压降与交叉耦合前馈、反电动势前馈。

### 5.4 FOC 与功率输出

[foc.cpp](../../Firmware/MotorControl/foc.cpp) 将电流测量和输出计算分开处理。`FieldOrientedController::update()` 锁存当周期目标、相位与时间戳，真正的电流 PI 和调制计算发生在请求 PWM 输出时。

1. **坐标变换**：Clarke 变换把三相电流变成静止坐标系 `Iα/Iβ`；用采样时刻的电角度做 Park 变换得到 `Id/Iq`。
2. **电流调节**：电流模式下，d、q 轴各自按目标与实测电流之差执行 PI，并叠加电压前馈。电感有效时，增益为 `Kp = 带宽 × 相电感`、`Ki = 带宽 × 相电阻`。云台电压模式直接使用电压目标。
3. **电压与调制**：用母线电压归一化目标电压，电流环在调制饱和时缩放矢量并衰减积分。按预计 PWM 生效时刻补偿电角度，逆 Park 变换后用空间矢量调制（SVM）生成三相占空比。
4. **反馈与监测**：保存实际施加的 `Vα/Vβ` 给无感估计器使用；根据调制量和电流估算母线电流及功率。`motor.current_control.Iq_setpoint` 与 `Iq_measured` 可用于分析转矩跟随，均不同于直流电源电流。

### 5.5 齿槽转矩补偿

`controller.start_anticogging_calibration()` 在轴无错误时启动逐点标定。控制器在位置和速度误差满足阈值后记录保持位置所需的速度积分转矩，形成 3600 点补偿表。表有效且 `controller.config.anticogging.anticogging_enabled` 开启时，按位置查表叠加前馈。可用 `controller.get_anticogging_value(index)` 检查表项。标定会主动移动电机，要求位置环已稳定，跨重启复用还要求位置基准可重复。

<a id="interfaces"></a>

## 6. 通信与输入

### 6.1 USB、UART 与对象访问

[init_communication()](../../Firmware/communication/communication.cpp) 根据配置启动通信服务。Fibre 允许主机按对象路径读写属性、调用方法，ASCII 使用行命令，CANSimple 用固定报文直接操作轴。三种路径会修改同一组运行变量，外部控制器应明确目标值由谁写入。

| 接口 | 当前实现 | 使用注意 |
| --- | --- | --- |
| [USB Native](../../Firmware/communication/interface_usb.cpp) | 分包式 Fibre，供 `odrivetool` 和 Python 使用 | 可访问对象树、修改配置、读取状态及调用函数。 |
| USB CDC | 虚拟串口，`config.usb_cdc_protocol` 选择流协议 | 默认为 `ASCII_AND_STDOUT`，也可配置为 Fibre。需要自动解析响应时注意标准输出混入。 |
| [UART](../../Firmware/communication/interface_uart.cpp) | UART A 对应 UART4，B 对应 USART2；默认 A 启用，115200 bit/s | 当前只有一个 UART 服务，A、B 同开会标记 `misconfigured` 并优先使用 A。服务读取 `uart0_protocol`；v3 板级的 UART C 为空。 |
| [I²C](../../Firmware/communication/interface_i2c.cpp) | 保留板级初始化、配置项及示例 | `start_i2c_server()` 为空，收发处理被注释，本提交无法直接使用 I²C 端点通信。 |

### 6.2 ASCII 命令

按行发送，支持可选校验。表中 `轴` 为 0 或 1，方括号包围可选参数。详见 [ascii_protocol.cpp](../../Firmware/communication/ascii_protocol.cpp) 和 [ASCII 协议说明](../ascii-protocol.rst)。

| 命令格式 | 含义 |
| --- | --- |
| `p 轴 位置 [速度前馈] [转矩前馈]` | 切换到位置控制并更新目标，未提供的可选前馈不会自动清零。 |
| `q 轴 位置 [速度限制] [转矩限制]` | 设置位置并可改写 `vel_limit`、`motor.config.torque_lim`。 |
| `v 轴 速度 [转矩前馈]` / `c 轴 转矩` | 分别选择速度或转矩控制，`c` 的单位为 N·m。 |
| `t 轴 位置` | 同时切换到位置控制和梯形轨迹输入模式，提交新目标。 |
| `f 轴` / `u 轴` | 读取本轴编码器的位置、速度 / 刷新该轴看门狗。 |
| `r 属性路径` / `w 属性路径 值` | 读写属性，例如 `r axis0.current_state`。路径从设备根开始，不带 `odrv0.`。 |
| `i` / `h` | 读取设备信息 / 查看简要帮助。 |
| `ss` / `se` / `sr` / `sc` | 保存配置 / 擦除配置 / 重启 / 清除整机错误。 |

`p`、`q`、`v`、`c` 只切换控制模式并写入相关输入，不会自动进入闭环或恢复 `PASSTHROUGH`。例如发过 `t` 再发 `v` 时，应确认输入模式也已改为适合速度指令的模式。

### 6.3 CANSimple

当前工程使用经典 CAN，默认 `odrv0.can.config.baud_rate = 250000`。每轴独立配置 `axis.config.can.node_id` 和 `is_extended`；恢复默认配置时节点号为轴号。标准帧使用 11 位标识符，高 6 位为节点号，低 5 位为命令号：`CAN ID = (node_id << 5) + cmd_id`。同一总线各轴应使用不同节点号，并统一波特率及帧格式。

下表按 [can_simple.hpp](../../Firmware/communication/can/can_simple.hpp) 和 [can_simple.cpp](../../Firmware/communication/can/can_simple.cpp) 整理。数据按小端序排列，`f32` 为单精度浮点，`i16/i32` 为有符号整数，`u8/u32/u64` 为无符号整数。多字段按字节从低到高列出。

| 命令号 | 功能 | 主要数据或作用域 |
| --- | --- | --- |
| `0x01` | 心跳 | 字节 0–3：轴错误 `u32`；4：当前状态；5、6：电机、编码器错误标志；7 的 bit 0 为控制器错误标志，bit 7 为轨迹完成标志。 |
| `0x02` | 软件急停 | 置目标轴 `ESTOP_REQUESTED`，由轴检查处理。 |
| `0x03` / `0x04` / `0x05` / `0x1D` | 读取分模块错误 | 电机 `u64`，编码器、无感估计器、控制器各 `u32`。 |
| `0x06` / `0x07` | 改节点号 / 请求状态 | 节点号 `u32` / 轴状态 `i32`。`0x08` 的启动配置回调未实现。 |
| `0x09` / `0x0A` | 位置与速度 / 编码器计数 | 前者为控制器反馈源的位置、速度两个 `f32`；后者为本轴累计计数和单圈计数两个 `i32`。 |
| `0x0B` | 设置控制模式 | `control_mode`、`input_mode` 各一个 `i32`。 |
| `0x0C` | 输入位置 | 位置 `f32`，速度前馈 `i16 × 0.001 turn/s`，转矩前馈 `i16 × 0.001 N·m`。 |
| `0x0D` / `0x0E` | 输入速度 / 输入转矩 | 速度和转矩前馈两个 `f32` / 转矩一个 `f32`。 |
| `0x0F` / `0x10` | 设置限制 / 开始齿槽标定 | 速度限制、电机电流限制各 `f32` / 调用标定方法。 |
| `0x11` / `0x12` / `0x13` | 设置轨迹参数 | 速度上限 / 加速与减速上限 / 惯量前馈系数，均为 `f32`。 |
| `0x14` / `0x15` | 查询 q 轴电流 / 无感估计 | `Iq` 目标和实测值 / PLL 位置和估计速度，各为两个 `f32`。 |
| `0x16` / `0x17` / `0x18` | 重启 / 查询母线 / 清错 | 重启整板 / 母线电压与电流两个 `f32` / 调用整机 `clear_errors()`。 |
| `0x19` / `0x1A` / `0x1B` | 设置线性计数或增益 | 线性计数 `i32` / 位置增益 `f32` / 速度比例和积分增益两个 `f32`。 |
| `0x1C` | 查询 GPIO 电压 | 数据帧首字节指定 GPIO 编号，返回电压 `f32`；引脚须能提供 ADC 读数。 |

例如节点 1 的位置输入帧 ID 为 `0x02C`。载荷 `00 00 80 3F F4 01 9C FF` 依次解码成 `1.0 turn`、`+0.5 turn/s`、`−0.1 N·m`。该帧只更新输入；是否运动还取决于状态和模式。相同节点的心跳 ID 是 `0x021`，编码器估计 ID 是 `0x029`。

多数读取命令接受远程帧或零长度数据帧。默认心跳周期为 100 ms，编码器估计周期为 10 ms；其他周期上报默认关闭。`axis.config.can` 中相应 `*_rate_ms` 设为 0 可关闭该项。集成可参考 [DBC](../../tools/odrive-cansimple.dbc)、[Python 示例](../../tools/can_dbc_example.py) 和 [CAN 指南](../can-guide.rst)。

### 6.4 外部输入与 GPIO

| 信号 | 处理过程 | 配置位置 |
| --- | --- | --- |
| [Step/Dir](../step-direction.rst) | Step 上升沿读取 Dir 并加减步数。线性位置为 `累计步数 / steps_per_circular_range`，环形模式按设定范围折算。 | `axis.config.enable_step_dir`、`step_gpio_pin`、`dir_gpio_pin` 和 `controller.config.steps_per_circular_range`。`step_dir_always_on` 可让待机时也计步。 |
| [RC PWM](../../Firmware/MotorControl/pwm_input.cpp) | TIM5 捕获高电平脉宽。小于 0.5 ms 或大于 2.5 ms 的脉冲被忽略，其余裁剪到 1–2 ms 后线性映射到 `[min, max]`。 | `odrv0.config.gpio1_pwm_mapping` 等配置的 `endpoint`、`min`、`max`；引脚应为 PWM 模式，可用通道随板型变化。 |
| [模拟输入](../analog-input.rst) | 独立低优先级线程每轮延时 10 ms，按 `min + 电压 / 3.3 × (max − min)` 更新映射端点。 | `odrv0.config.gpio3_analog_mapping` 或 `gpio4_analog_mapping`，对应引脚配置为 `ANALOG_IN`。 |
| 限位、抱闸与故障输出 | 数字输入经极性处理和消抖；数字输出控制抱闸，或用 `error_gpio_pin` 报告故障。 | `axis.min_endstop`、`axis.max_endstop`、`axis.mechanical_brake` 和整机 GPIO 配置。 |

引脚复用见[板级引脚说明](../pinout.rst)和 `board.cpp`。UART、PWM、模拟输入及编码器可能占用同一个物理引脚。更改引脚模式后保存并重启，检查 `odrv0.misconfigured`。RC PWM 停发后没有新值写入，不能假定目标会自动回零。

<a id="config"></a>

## 7. 配置与诊断

### 7.1 常用参数与源码默认值

这些数值用于理解初始行为。实际项目需根据电机铭牌、传感器规格、驱动板电压和电源吸收回馈能量的能力设置。已保存的用户配置会覆盖默认值。

| 对象 | 默认值 | 影响 |
| --- | --- | --- |
| [整机配置](../../Firmware/MotorControl/odrive_main.h) | `enable_brake_resistor = false`，`max_regen_current = 0 A`，`dc_max_negative_current = −0.01 A` | 默认不驱动制动电阻，允许的电源侧回馈电流很小。 |
| [轴配置](../../Firmware/MotorControl/axis.hpp) | `enable_watchdog`、`enable_step_dir`、`enable_sensorless_mode` 均为 `false` | 看门狗、脉冲控制与无感启动需单独启用。 |
| [电机配置](../../Firmware/MotorControl/motor.hpp) | `pole_pairs = 7`，`torque_constant = 0.04 N·m/A`，`current_lim = 10 A` | 极对数决定机械角与电角的关系；转矩常数将转矩需求换算为电流。 |
| 电机标定与电流环 | `calibration_current = 10 A`，`resistance_calib_max_voltage = 2 V`，`current_control_bandwidth = 1000 rad/s` | 校准激励和电流 PI 参数。小电机应先核对允许电流。 |
| [编码器配置](../../Firmware/MotorControl/encoder.hpp) | `INCREMENTAL`，`cpr = 8192`，`use_index = false` | 默认按增量反馈处理，上电不会自动获得绝对位置。 |
| [控制器配置](../../Firmware/MotorControl/controller.hpp) | `POSITION_CONTROL` + `PASSTHROUGH`，`vel_limit = 2 turn/s`，`vel_limit_tolerance = 1.2` | 默认限速开启，超速检查阈值为 `2.4 turn/s`。 |
| [轨迹配置](../../Firmware/MotorControl/trapTraj.hpp) | `vel_limit = 2 turn/s`，`accel_limit = decel_limit = 0.5 turn/s²` | 仅影响轨迹生成。`controller.config.inertia` 默认 0，加速度前馈为零。 |

### 7.2 保存、恢复和升级

[配置管理器](../../Firmware/MotorControl/nvm_config.hpp) 按固定顺序存储配置结构，加载时结合 `config_version` 校验 CRC16。两轴各自保存编码器、无感估计器、运动控制器、轨迹、限位、抱闸、电机、温度和轴配置。实时目标、估计位置、当前状态和错误位不属于这组配置。

| 操作 | 固件行为 |
| --- | --- |
| 修改属性 | 先修改 RAM。部分属性的 setter 立即重算参数，如电流环增益；引脚复用等启动期配置需要重启。 |
| `odrv0.save_configuration()` | 任一电机仍使能时拒绝保存并返回 `false`。否则先计算存储尺寸，再写入并提交，随后复位。重新连接后核查 `user_config_loaded` 和具体参数。 |
| `odrv0.erase_configuration()` | 擦除 NVM 并复位，下次启动回退到默认配置，影响两轴。 |
| `odrv0.reboot()` | 直接复位，尚未保存的运行期改动丢失。 |
| `odrv0.clear_errors()` | 清整机和两轴相关模块的错误，重置 SPI 错误率；若启用制动电阻则重新使能该通路。不会重新执行校准。 |

`user_config_loaded` 是成功加载的配置字节数。若重启后参数恢复默认值，应核对保存时两轴是否均已解除使能，以及固件版本和配置布局是否匹配。修改配置结构时要同步检查 `config_read_all()`、`config_write_all()` 和 `config_version`，尤其要注意字段顺序改变但总长度未变的情况。

[odrivetool](../../tools/odrivetool) 提供 `backup-config` 和 `restore-config` 进行 JSON 配置迁移，`dfu` 用于固件升级。跨版本恢复后应查看属性缺失或写入失败提示，复查板型、标定、限流及启动选项。配置工具实现见 [configuration.py](../../tools/odrive/configuration.py)。

### 7.3 运行观测

- **运行状态**：读取 `odrv0.vbus_voltage`、`odrv0.ibus`、`axis.current_state`、`axis.motor.is_armed` 及各模块 `error`。`odrv0.ibus` 为整机估算电流的报告值，`axis.motor.I_bus` 表示单电机贡献。
- **跟随性能**：依次比较 `input_pos`、`pos_setpoint`、反馈位置，再比较 `vel_setpoint`、反馈速度及 `Iq_setpoint`、`Iq_measured`。可用 [utils.py](../../tools/odrive/utils.py) 中的 `start_liveplotter()` 观察趋势。
- **实时性**：用 `n_evt_sampling`、`n_evt_control_loop` 查看计数增长；`task_timers_armed` 触发一次控制周期计时，在整机和轴的 `task_times` 中查看分段耗时。`system_stats` 提供运行时间、堆栈和通信统计。
- **板载示波器**：[oscilloscope.hpp](../../Firmware/MotorControl/oscilloscope.hpp) 定义了 4096 点缓存，但本版 `odrive_main.h` 中触发源和数据源均为 `nullptr`。要采集指定内部信号，需在固件中接入信号源，主机实时轮询也无法代替 8 kHz 同步记录。

<a id="safety"></a>

## 8. 保护与制动

### 8.1 故障层级与定位

错误字段是位掩码，同一字段可同时包含多个原因。先保留故障现场，再沿“整机 → 轴 → 子模块”检查。[错误枚举](../../tools/odrive/enums.py) 给出位值，[排障指南](../troubleshooting.rst) 提供硬件检查思路。

| 读取位置 | 典型结果 | 下一步 |
| --- | --- | --- |
| `odrv0.error` | 母线欠压、过压、过流、回馈过流或制动异常 | 检查供电、回馈路径和制动配置。`ODrive::disarm_with_error()` 同时解除两轴及制动电阻使能，电机可能伴随 `SYSTEM_LEVEL`。 |
| `axis.error` | `INVALID_STATE`、`WATCHDOG_TIMER_EXPIRED`、限位、急停或模块失败 | 确认请求的前置条件、通信周期及限位状态。若是 `MOTOR_FAILED` 等汇总位，继续读对应模块。 |
| `axis.motor.error` | `DRV_FAULT`、电流异常、过温、采样或调制错误 | 查看 `axis.last_drv_fault`、有效电流限制、温度和母线电压；解析时保留完整 64 位。 |
| `axis.encoder.error` | 计数与极对数不匹配、无响应、非法霍尔状态或 SPI 通信失败 | 核对接线、电平、传感器模式、CPR、极对数和索引。 |
| `axis.controller.error` | `OVERSPEED`、`INVALID_ESTIMATE`、`SPINOUT_DETECTED` | 比较反馈源和速度单位，检查相位偏移、负载和增益。 |
| `axis.sensorless_estimator.error` | 估计器增益不稳定或电流测量未知 | 检查采样有效性和 PLL 配置，复核电机参数、磁链及启动斜坡。 |

例如 `axis.error = 0x40` 只说明电机模块报告失败。若 `motor.error = 0x01000000`，对应 `SYSTEM_LEVEL`，应继续读 `odrv0.error`；若 `motor.error = 0x00001000`，则对应 `CURRENT_LIMIT_VIOLATION`，先检查实际电流和有效限流值。

### 8.2 限流、温度与运动异常

- **电流限制**：`current_lim` 参与指令限幅。固件结合采样量程和温度降额求出 `effective_current_lim`，实测电流矢量幅值超过 `effective_current_lim + current_lim_margin` 时触发保护。测量放大器饱和与电流超限有不同错误位。
- **温度降额**：[thermistor.cpp](../../Firmware/MotorControl/thermistor.cpp) 将 ADC 读数换算并滤波。温度从 `temp_limit_lower` 升至 `temp_limit_upper` 时，允许电流线性降至零；当前过温故障判据为达到上限再加 5 °C。板载功率管温度监测默认开启，外接电机热敏电阻默认关闭，使用时需配置输入及换算系数。
- **超速**：速度目标限幅和实测超速报警分别由 `enable_vel_limit`、`enable_overspeed_error` 控制。启用报警时，反馈速度绝对值超过 `vel_limit × vel_limit_tolerance` 会报错。
- **异常换相或失控检测**：控制器比较滤波后的机械功率和电功率。机械功率低于负阈值而电功率高于正阈值时，触发 `SPINOUT_DETECTED`。应优先核对换相偏移、编码器方向和机械连接。

### 8.3 直流母线与两类制动

减速时电机可能向母线送电。[update_brake_current()](../../Firmware/MotorControl/low_level.cpp) 汇总已使能电机的 `I_bus`，以正值表示从电源吸收电流、负值表示回馈。两轴一驱动一制动时，电流可部分抵消。

1. 启用 `enable_brake_resistor` 后要求 `brake_resistance > 0`。根据 `−两轴电流和 − max_regen_current` 计算电阻需吸收的电流，再结合电阻和母线电压求占空比。
2. 若启用 `enable_dc_bus_overvoltage_ramp` 且起止电压有效，母线电压升高时附加制动占空比。总占空比限制在 0–95%，达到上限时记录 `brake_resistor_saturated`。
3. 加入制动电阻消耗的电流后，用 `dc_max_positive_current`、`dc_max_negative_current` 检查电源侧电流。`max_regen_current` 是制动介入计算用的回馈幅值，`dc_max_negative_current` 是带符号的负向保护阈值。母线欠压、过压另由 `do_fast_checks()` 检查。

制动电阻负责消耗再生能量；[机械抱闸](../../Firmware/MotorControl/mechanical_brake.cpp) 则由独立 GPIO 控制，用于保持机构。`Motor::arm()` 发出释放指令，轴进入 `IDLE` 时发出抱闸指令，需匹配 `GPIO_MODE_MECH_BRAKE` 和有效电平。解除电机使能本身不保证机构立即静止。

### 8.4 限位、看门狗与急停

[限位输入](../../Firmware/MotorControl/endstop.cpp) 可设置 `gpio_num`、`is_active_high`、`debounce_ms` 和 `enabled`。非回零状态下，已启用的限位从未触发变为触发时置相应错误。诊断时同时检查 `endstop_state` 和错误位，特别注意上电时开关已压下的情形。

轴看门狗根据 `watchdog_timeout`（秒）和控制频率换算倒计数。启用 `enable_watchdog` 后每个控制周期检查，超时报 `WATCHDOG_TIMER_EXPIRED` 并解除该轴使能。可通过 `axis.watchdog_feed()`、ASCII `u` 或有效运动命令刷新。**本版 CANSimple 在匹配节点后、分发具体命令前就刷新看门狗**，所以持续查询状态也可能掩盖目标指令中断。若应用需要监测目标新鲜度，应单独记录最后一次有效目标的时间。

CAN `0x02` 只向匹配轴写入软件急停错误。需要两轴联动停止的上层控制器应分别跟踪两轴状态；对人身安全有要求的系统需独立的硬件安全措施。

<a id="workflows"></a>

## 9. 典型工作流程

### 9.1 先读取设备状态

使用与设备固件匹配的 Python 包。以下示例按 [odrive.find_any()](../../tools/odrive/__init__.py) 和 `dump_errors()` 的接口读取两轴状态，不修改配置。多板环境应为 `find_any()` 指定目标 `serial_number`。

```python
import odrive
from odrive.utils import dump_errors

device = odrive.find_any(timeout=10)
if device is None:
    raise TimeoutError("未发现 ODrive")

print("序列号:", device.serial_number, "母线电压:", device.vbus_voltage)
print("已加载配置字节数:", device.user_config_loaded, "配置异常:", device.misconfigured)
for index, axis in enumerate((device.axis0, device.axis1)):
    print("轴:", index, "状态:", axis.current_state, "使能:", axis.motor.is_armed)
    print("电机已校准:", axis.motor.is_calibrated, "编码器就绪:", axis.encoder.is_ready)
    print("本轴位置 [turn]:", axis.encoder.pos_estimate, "速度 [turn/s]:", axis.encoder.vel_estimate)
dump_errors(device, clear=False)
```

### 9.2 有感永磁电机首次调试

| 阶段 | 操作 | 判断依据 |
| --- | --- | --- |
| 识别硬件 | 核对板型、电压等级、母线供电、回馈路径和传感器接线。确认校准运动有足够空间。 | 设备版本匹配，母线电压合理，无配置冲突。 |
| 配置参数 | 按电机和编码器规格设置类型、极对数、转矩常数、校准激励、电流限制、CPR、索引和速度限制。 | 解除使能时手动转动机构，核对每圈计数、位置变化和信号稳定性。 |
| 执行校准 | 请求 `FULL_CALIBRATION_SEQUENCE`，记录各阶段的状态与错误。 | 回到待机，电机已校准、编码器已就绪、相关错误位为零。 |
| 选择工作模式 | 设置控制模式和输入模式，确认目标值及前馈。请求闭环，确认使能后下发小幅目标。 | 切入位置模式时固件会尝试用当前位置初始化目标；进入闭环后核对 `input_pos` 再发送新目标。 |
| 验证运动 | 比较输入、内部设定值、反馈和 q 轴电流，观察加减速时的母线电压。 | 方向、单位与跟随误差符合预期，实际运动稳定，无持续限流或回馈故障。 |
| 保存复查 | 请求待机，确认两轴均已解除使能，再保存需要持久化的配置。 | 重启后重新连接并读回参数；按传感器类型验证索引搜索或重新校准要求。 |

### 9.3 收到位置命令但电机未按预期移动

以 CAN `0x0C` 为例，沿数据路径查找第一个与预期不符的位置：

1. `controller.input_pos` 未改变：检查节点号、帧格式、字节序和目标轴，确认 Step/Dir、模拟量或其他主机是否覆盖了目标。
2. `input_pos` 已变，`pos_setpoint` 不变：检查输入模式、轨迹参数以及是否刚刚切入位置模式。`INACTIVE`、`MIRROR` 等模式不会直接采用该位置目标。
3. `pos_setpoint` 已变，电机无输出：检查 `current_state`、`motor.is_armed`、控制模式、有效电流限制和各级错误。仅写输入不会使能功率级。
4. 电流存在但位置偏差大：核对实际选用的负载编码器、机械抱闸、传动连接、限流和换相校准。若 CAN `0x09` 与 ASCII `f` 不一致，先确认两者是否在读取同一个编码器。

<a id="development"></a>

## 10. 构建与测试

### 10.1 从接口定义到固件镜像

1. 根据[开发指南](../developer-guide.rst)准备 Make、Tup、Arm GNU 交叉编译器以及 Python 3、PyYAML、Jinja2、jsonschema。复制 [tup.config.default](../../Firmware/tup.config.default) 为 `Firmware/tup.config`，设置与实板一致的 `CONFIG_BOARD_VERSION`。
2. [Tupfile.lua](../../Firmware/Tupfile.lua) 的公开板型表列出 `v3.1`、`v3.2`、`v3.3`、`v3.4-24V`、`v3.4-48V`、`v3.5-24V`、`v3.5-48V`、`v3.6-24V`、`v3.6-56V`。配置模板中的板型示例默认被注释。
3. 在 `Firmware/` 下执行 `make`。[Makefile](../../Firmware/Makefile) 生成版本信息并调用 Tup。生成器根据 `odrive-interface.yaml` 和 Fibre 模板输出 `autogen/interfaces.hpp`、`function_stubs.hpp`、`endpoints.hpp`、`type_info.hpp`，参与固件编译和链接。
4. 主要产物为 `Firmware/build/ODriveFirmware.elf`、`.hex`、`.bin` 和 `.map`。Make 还会更新 Python 与 Arduino 枚举，并调用 [create_can_dbc.py](../../tools/create_can_dbc.py) 生成 DBC。CAN 报文的具体编码仍由 `can_simple.cpp` 实现，修改协议需要同时检查生成脚本与收发代码。
5. `make flash` 通过 OpenOCD 和 ST-Link 烧录，`make gdb` 用于调试；USB DFU 升级入口见 [dfu.py](../../tools/odrive/dfu.py)。烧录前核对板型和电压等级，保留现有配置备份。

### 10.2 上位机与测试入口

| 任务 | 源码入口 | 适用范围 |
| --- | --- | --- |
| 图形化调试 | [GUI 前端](../../GUI/src/views/) · [Python 服务](../../GUI/server/odrive_server.py) | 页面包含启动、配置向导和仪表盘。服务提供设备发现、属性读写、函数调用和数据采样。 |
| 嵌入式主机接入 | [ODriveArduino.cpp](../../Arduino/ODriveArduino/ODriveArduino.cpp) | 通过串口封装位置、速度、轨迹和状态请求。旧库 `SetCurrent()` 使用 `c` 命令，本固件按转矩解释，移植时需核对单位。 |
| 主机端单元测试 | [Firmware/Tests](../../Firmware/Tests/) | `CONFIG_DOCTEST=true` 时使用主机 `g++`、C++17 编译并运行 `test_runner.exe`，覆盖 CAN 信号、轨迹、计时器和队列等逻辑。 |
| 硬件集成测试 | [tools/odrive/tests](../../tools/odrive/tests/) · [测试说明](../testing.rst) | 包含校准、闭环、编码器、CAN、UART、NVM、GPIO、PWM、模拟输入和 Step/Dir 等测试，按测试项目准备对应台架与接线。 |

本文基于仓库源码和随附文档进行静态分析，未执行固件构建、烧录或带电运动测试。具体电流能力、控制耗时、通信负载和机械响应需要在目标硬件上验证。
