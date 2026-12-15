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

## FreeRTOS 任务如何协作

接收中断把数据交给队列，解析任务完成换算后再通知下游。沿着下表可以从外设回调追踪到最终的发送任务。

| 数据来源 | 传递方式 | 消费任务与输出 |
| --- | --- | --- |
| CAN1 接收中断 | `q_imu_raw`，16 个 CAN 帧 | `task_imu_rx` 更新 `g_imu_data`，置位 `EVT_IMU_READY` |
| USART1 接收回调 | `q_gps_raw`，4 个 GPS 数据块指针 | `task_gps_rx` 更新 `g_gps_data`，置位 `EVT_GPS_READY` |
| IMU 和 GPS 共享数据 | `task_nav` 等待 IMU 事件，再检查 GPS 事件 | 复制数据快照，分组发送到 CAN2 |
| CAN2 接收中断 | `q_can2_rx`，8 个 CAN 帧 | `task_can2` 组装结果，通过 `q_nav_result` 传递结果指针，队列深度为 4 |
| ADC 循环 DMA | `task_adc` 读取缓冲区，更新 `g_adc_data` 并置位 `EVT_ADC_READY` | `task_tx_pack` 处理 ADC 事件，再检查 U34 结果队列 |

事件位只表示有数据可读。若生产者在消费者读取前多次置位，消费者可能只看到最新快照。排查漏采时，需要结合发送序号、接收记录和任务计数，不能只看事件次数。

## CAN2 与 U34 的通信约定

每帧使用标准 ID 和 8 字节载荷，多字节字段按小端序排列。下表按载荷中的先后顺序列出字段，字节下标从 0 开始。

| 方向 | CAN ID | 载荷布局 |
| --- | --- | --- |
| STM32 → U34 | `0x110`、`0x111`、`0x112` | 每帧两个 float32，依次为 Ax/Ay、Az/Gx、Gy/Gz。加速度单位为 m/s²，角速度为 °/s |
| STM32 → U34 | `0x113` | IMU tick（uint32）、序号、有效标志、2 字节保留位 |
| STM32 → U34 | `0x120`、`0x121` | 纬度、经度各占一帧，均为 float64，单位为度 |
| STM32 → U34 | `0x122`、`0x123` | 前者为速度和航向两个 float32。后者为海拔 float32、定位质量、卫星数、2 字节保留位 |
| STM32 → U34 | `0x124` | GPS tick（uint32）、序号、定位有效标志、2 字节保留位 |
| U34 → STM32 | `0x210`、`0x211` | 每帧两个 float32，依次为 roll/pitch、yaw/车速 |
| U34 → STM32 | `0x212` | 温度、转速（uint16）、扭矩、油门、横向加速度（int16，字节 5–6） |
| U34 → STM32 | `0x213` | 电压、电流各为 uint16，纵向加速度为 int16（字节 4–5） |
| U34 → STM32 | `0x214`、`0x215` | 固件从前者读取航向，从后者的字节 0 读取 GPS 有效标志 |

收到 `0x210` 时，接收任务开始新一组并清除旧组位图。六个 ID 收齐后，位图为 `0x3F`。固件用此时 STM32 的 `HAL_GetTick()` 标记结果，同组 MOTOR 和 NAV 包共用该时间戳。上位机可以据此关联姿态和车速，两个包的序号各自递增。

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

### 示例：用 Python 还原十路 ADC

下面的函数只处理已经通过长度、帧尾和 CRC 检查的 ADC 包载荷。完整包长 27 字节，传入函数的是 `frame[8:23]`。返回列表按 DMA 通道顺序排列，仍为 0–4095 的计数值。

```python
def decode_adc(payload: bytes) -> list[int]:
    if len(payload) != 15:
        raise ValueError("ADC 载荷必须为 15 字节")
    values = []
    for i in range(0, 15, 3):
        b0, b1, b2 = payload[i:i + 3]
        values.extend([(b0 << 4) | (b1 >> 4), ((b1 & 0x0F) << 8) | b2])
    return values


sample = bytes.fromhex("12 3A BC 00 0F FF 00 10 02 00 30 04 00 50 06")
assert decode_adc(sample) == [291, 2748, 0, 4095, 1, 2, 3, 4, 5, 6]
```

使用 Python 3.9 或更高版本运行。断言通过时没有输出。若相邻两个通道同时异常，优先核对中间字节的高、低四位是否分配正确。

## 联调建议

1. **先检查 ADC 包**。核对长度、CRC 和通道顺序。只连接模拟输入时，可独立检查这条链路。
2. **再检查 IMU**。依次观察 `dbg_can1_isr`、`dbg_accel_rx`、`dbg_gyro_rx` 和 `dbg_evt_imu_ready`。当前解析器集齐两种帧后发布，时间戳取自角速度帧。需要验证两帧是否同周期时，请对照传感器协议和带时间戳的总线记录。
3. **最后检查 U34 回传**。若只有 ADC 包，先确认 CAN2 上的六帧是否齐全。MOTOR 和 NAV 都依赖 U34 回传，单独接入 IMU 不会产生这两类包。
