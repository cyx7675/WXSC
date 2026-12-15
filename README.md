# CRT-WXSC

基于 **STM32F407、FreeRTOS 和 STM32 HAL** 的车辆数据采集与无线遥测固件。STM32 同时采集十路模拟信号、六轴 IMU 和 GPS 数据，通过 CAN2 与 U34 ECU 交换数据，再将采集值、姿态和电机状态通过 E34 无线数传模块送往上位机。

本分支包含 STM32 端固件。扩展卡尔曼滤波（EKF）由 U34 执行，模拟量的工程单位换算由上位机完成。

## 数据流

```mermaid
flowchart LR
    IMU["六轴 IMU"] -->|CAN1| F4["STM32F407"]
    GPS["GPS"] -->|USART1 DMA + IDLE| F4
    ADC["5 路线位移 · 1 路角位移 · 4 路压力"] -->|ADC1 + DMA| F4
    F4 -->|CAN2 · IMU / GPS| ECU["U34 ECU · EKF"]
    ECU -->|CAN2 · 姿态 / 车辆状态| F4
    F4 -->|USART2 DMA| E34["E34"]
    E34 -->|无线链路| PC["上位机"]
```

## 快速构建

1. 在 Keil µVision 5 中安装工程指定的 **Arm Compiler 5.06 update 5（build 528）** 和 **Keil.STM32F4xx_DFP 2.17.1**。
2. 打开 [MDK-ARM/CRT-WXSC.uvprojx](MDK-ARM/CRT-WXSC.uvprojx)，选择目标 `CRT-WXSC`。工程设备为 `STM32F407VETx`。
3. 按 **F7** 构建，检查 Build Output 中的错误和警告。输出目录为 `MDK-ARM/CRT-WXSC/`，工程配置生成 `CRT-WXSC.axf` 和 `CRT-WXSC.hex`。

仓库已包含 HAL、FreeRTOS 和初始化代码。仅编译时无需重新生成工程。修改外设配置时可参考 [CRT-WXSC.ioc](CRT-WXSC.ioc)，其中记录的版本为 STM32CubeMX 6.17.0 和 STM32Cube FW_F4 V1.28.3。

> **调试前注意**　工程启用了 `UpdateFlashBeforeDebugging`。若要保留板上固件，请先检查下载设置和调试初始化脚本。仅验证构建时使用 F7。

## 从输入到输出

| 接口 | 固件行为 | 源码入口 |
| --- | --- | --- |
| ADC1 | TIM3 触发，DMA 循环搬运。按缓冲区下标 0–4、5、6–9 依次存放线位移、角位移和压力。默认 `ADC_EMA_SHIFT=0`，输出 12 位原始计数 | [task_adc.c](MDK-ARM/Src/task_adc.c) |
| CAN1 | IMU 约定使用标准 ID `0x7F`、DLC 8。`55 51` 表示加速度，`55 52` 表示角速度，每帧包含三个小端有符号 16 位数 | [task_imu_rx.c](MDK-ARM/Src/task_imu_rx.c) |
| USART1 | DMA + 空闲检测接收 GPS 数据，解析 RMC 和 GGA 语句 | [task_gps_rx.c](MDK-ARM/Src/task_gps_rx.c) |
| CAN2 发送 | `0x110–0x113` 发送 IMU，`0x120–0x124` 发送 GPS | [task_nav.c](MDK-ARM/Src/task_nav.c) |
| CAN2 接收 | 收齐 U34 的 `0x210–0x215` 六帧后，将结果交给发送任务 | [task_can2.c](MDK-ARM/Src/task_can2.c) |
| USART2 | 通过 DMA 串行发送三类二进制包 | [task_tx_pack.c](MDK-ARM/Src/task_tx_pack.c) |

两路串口正常工作配置均为 **115200、8N1**。外设回调见 [main.c](Core/Src/main.c)，任务、队列和同步对象见 [freertos.c](Core/Src/freertos.c)，串口初始化见 [usart.c](Core/Src/usart.c)。

## 上位机解包

先查找帧头字节 `55 AA`，再按第 3 字节的类型确定整包长度。下表为固件设计发送节奏，实际接收率受输入和无线链路影响。

| type | 包 | 总长度 | 发送条件 | 载荷 |
| --- | --- | ---: | --- | --- |
| 0 | ADC | 27 B | ADC 就绪，目标 200 Hz | 10 路 12 位计数，压缩为 15 B |
| 1 | NAV | 22 B | 每两组 U34 结果发送一次，输入 50 Hz 时为 25 Hz | 姿态角、横向和纵向加速度 |
| 2 | MOTOR | 23 B | 每组 U34 结果发送一次，目标 50 Hz | 电机温度、转速、扭矩、油门、电压、电流、车速 |

```text
55 AA | type (1 B) | seq (1 B) | timestamp (4 B) | payload | CRC16 (2 B) | AA 55
```

- 多字节整数字段采用小端序。时间戳单位为毫秒。按包类型分别跟踪序号，处理 8 位序号回绕。
- CRC-16/MODBUS 从帧头算到载荷末尾，排除 CRC 和帧尾。校验失败时丢弃候选帧并重新搜索帧头。
- ADC 从偏移 8 开始，每三个字节 `b0 b1 b2` 还原两个相邻通道。第一路为 `(b0 << 4) | (b1 >> 4)`，第二路为 `((b1 & 0x0F) << 8) | b2`。例如 `12 3A BC` 对应 `0x123`、`0xABC`。
- 姿态角和车速的有符号整数值分别除以 100 得到度和 m/s。电机原始量的定标需与 U34 约定。完整字段顺序见 [app_types.h](MDK-ARM/Inc/app_types.h)。

## 联调建议

1. **先检查 ADC 包**。核对长度、CRC 和通道顺序。只连接模拟输入时，可独立检查这条链路。
2. **再检查 IMU**。依次观察 `dbg_can1_isr`、`dbg_accel_rx`、`dbg_gyro_rx` 和 `dbg_evt_imu_ready`。当前解析器集齐两种帧后发布，时间戳取自角速度帧。需要验证两帧是否同周期时，请对照传感器协议和带时间戳的总线记录。
3. **最后检查 U34 回传**。若只有 ADC 包，先确认 CAN2 上的六帧是否齐全。MOTOR 和 NAV 都依赖 U34 回传，单独接入 IMU 不会产生这两类包。
