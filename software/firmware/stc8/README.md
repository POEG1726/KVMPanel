# STC8 电源管理

目标芯片为 STC8G1K08A-36I-DFN8，8 KiB 程序 Flash、4 KiB Data Flash、256 B 内部 RAM 和 1 KiB 片内 XRAM。固件和 SDCC 构建入口在本目录。T113 的串口和升级程序随 Buildroot 构建。 [08A 选型表](https://www.stcmicro.com/cn/stc/stc8g1k08a.html) · [T113 配套源码](../../os/buildroot/package/kvmpanel-stc-power/)

## 固件行为

- SDCC 启动钩子先锁存 P5.4=1、P5.5=0、P3.3=0，再配置推挽输出。P5.4 为高时 Q5 拉低 T113 RESET。P5.5 为高时 Q4/Q2 打开 VCC-PD，P3.3 为高时驱动主电源使能。P3.2 为 ADC2 模拟输入。P3.0 为 UART RX 输入，关闭数字内部上拉。P3.1 为 UART TX。
- ADC 一直开启并逐次重启转换。状态机每 5 ms 取最新样本，使用四分之一权重 IIR、两个窗口和迟滞。沿用按键的 100 nF 硬件消抖，固件无消抖计时。滤波值确认双键后，从原始样本进入窗口的时刻计算按住时长。原始样本离开双键迟滞窗口即取消长按。FUNC 和单键电平只用于退出双键状态，STC 不上报按键事件。
- 关机后要观察到全松开才接受新的双键短按。短按窗口为 50–500 ms，完整松开后才开机。持续双键达到 10 s 时优先拉低主电源，随即拉低 T113 RESET、关闭 PD 域，再排队保存 `power_flag=0`。松手只重新允许识别下一次手势。
- 开机先保持复位，开主电源后 20 ms 开 PD，最早 150 ms 释放 RESET。状态机保证发出 PD 使能后再等至少 130 ms。断电后的放电等待和恢复标志为 1 时的冷启动等待暂定 500 ms。20、150 和 500 ms 都需要根据实测复核。
- Data Flash 地址 `0x0000–0x03ff` 使用两个 512 B 扇区。每条记录含一个 0/1 标志、16 位序号、互补字节、CRC 和最后写入的提交字节。换扇区时保留最新有效记录所在扇区。开主轨后保存 1，正常关机在保存 0 后关轨，强关在关轨后保存 0。意外掉电时沿用最后提交的值。空白或无有效记录时保持关机。按键长按进行中延后扇区擦除，字节写入分散到状态机循环。
- 从固件 1.1 起，在配置系统时钟后启动 STC 硬件看门狗。固件 1.4 起使用 `WDT_PS=4`，即 32 分频，标称超时约 6.83 s（1.1–1.3 为 8 分频，约 1.71 s）。延长超时是为了让 T113 在 STC 复位前来得及拉起 UPDATE_HOLD，见下文的系统心跳。主循环完成一个新 5 ms 节拍的状态机和 Flash 处理后喂狗。超时复位会重新走安全引脚初始化和 `power_flag` 恢复流程。STC 复位期间 IO 为高阻，T113 拉起 UPDATE_HOLD 时不受影响，否则可能经历一次断电重启。ISP 硬件选项仍关闭上电自动启动看门狗，由应用固件启动。受控超时后的整板恢复和软件复位进入 ISP 都待实测。 [STC8G 手册 §6.2.1](https://www.stcmicro.com/datasheet/STC8G-en.pdf)

## 系统心跳与互相重启

固件 1.4 起，T113 与 STC 互相监护。T113 的 `kvmpanel-stc-power heartbeat` 服务每 1 s 发一次 `CMD_HEARTBEAT`，值为超时秒数（10，上限 60，0 表示解除）。STC 只在 T113 运行时（已释放复位、无关机或 ISP 请求）布防。距最后一次心跳满 10 s 时，STC 依次拉低 RESET、关 PD、关主电源，放电 500 ms 后按正常时序重新上电。这一过程不写 Data Flash，`power_flag` 保持 1。T113 只是应用异常时不触发，由 systemd 重启应用。

- 布防只靠运行中收到的心跳。每次上电、复位或重启后，T113 发来第一次心跳才开始计时，因此停在 U-Boot、FEL 或开机阶段卡住时，STC 不会断电。开机阶段由 T113 片上看门狗负责。
- 准备关机、进入 ISP、强关、任何断电和离开运行状态都会解除布防。服务收到 SIGTERM（关机、重启、`systemctl stop`）时先发 0 再退出。升级程序在进入 ISP 前也会先发 0。旧固件会拒收这条命令，升级程序忽略这个错误。
- 心跳回复的低字节为状态字，高字节 bit 7 表示已布防，低 3 位记录这次上电的原因：1 为双键短按，2 为 STC 上电后按标志恢复，3 为 STC 看门狗复位后恢复，4 为 STC 其他复位（`CMD_RESTART`、退出 ISP）后恢复，5 为心跳超时重启。原因保存在 STC 内存，断电时清零。STC 在 `main` 开头读 `PCON.POF` 和 `WDT_CONTR.WDT_FLAG` 区分前三种复位，随后清除这两个标志（手册 §6.5.1、§6.2.1）。服务在原因或布防状态变化时写入日志。
- STC 停止应答时，T113 用 UPDATE_HOLD 保住自己。STC 卡死时输出锁存不变，T113 不会掉电；只有 STC 看门狗复位、IO 变成高阻的那一刻才有风险。心跳超时（约 175 ms 没有回复）后，服务再查一次状态，仍超时就拉高 PG11，持续查询状态。看到 STC 已重新驱动主轨和 PD、释放复位且没有待关机、ISP 或 Flash 错误后，才拉低 HOLD。从 STC 停止应答到拉起 HOLD 约 1.4 s，远小于 6.83 s 的看门狗超时。STC 的回复被拒（旧固件）时不触发。STC 一直不回来时，HOLD 保持拉高。这时 STC 的断电、强关和心跳重启都失效，但本来也已经无法工作。T113 不能硬件复位 STC，只能等它自己的看门狗复位。
- T113 也可以主动重启 STC：`kvmpanel-stc-power restart` 拉高 HOLD 后发 `CMD_RESTART 1`。STC 回复后约 50 ms 用 `IAP_CONTR=0x20` 软件复位，期间不动输出，复位后按标志重新接管，工具确认接管后再拉低 HOLD，T113 不断电。`restart --power-cycle` 先 `sync`，再发 `CMD_RESTART 0`：STC 先按正常顺序断电，放电 500 ms 后复位，再经 500 ms 上电，作为 HOLD 路径失效时的后备。两种方式都要求运行中、`power_flag` 已持久为 1、无待写和 Flash 错误。
- 所有 STC 命令共用 `/run/lock/kvmpanel-stc-power` 锁。心跳每次只在交换期间持锁并打开串口，关闭前清除 `TIOCEXCL`。锁被占用时跳过这一拍。其他子命令最多等锁 2 s。

## 温度

STC8G1K08A 没有温度传感器。手册中 ADC 第 15 通道是 1.19 V 内部基准，与温度有关的只有 HIRC 温漂。DFN8 的 6 个 IO 都已占用，不能外接 NTC。板温先用 T113 的 THS：`kvmd` 每 1 s 读 `cpu-thermal`，作为 `board` 消息的 `soc_temp_c` 下发。降频、告警等措施以后再定。

## 时钟和 IAP

使用 ISP 设置的 11.0592 MHz HIRC，`CLKDIV=6` 后 `SYSCLK=1.8432 MHz`。08A 有两个 16 位定时器。Timer 0、Timer 1 均用 1T 模式 0 自动重载。Timer 0 每次计数 9216 个周期，重装值 `0xDC00`，得到 5 ms。UART1 模式 1 使用 Timer 1，每次计数 48 个周期，重装值 `0xFFD0`，波特率为 `1,843,200 / (48 × 4) = 9600`。两项分频的量化误差均为 0，波特率的相对误差等于 HIRC 频差。08A 手册给出 25 °C 时 ±0.3%，即标称 9600 bps 时约 ±29 bps，并给出 −40 至 +85 °C 时 −1.38% 至 +1.42% 的频率漂移。板上的校准结果和温漂待实测。

`ADCCFG=0x2F` 选择右对齐 10 位结果，ADC 时钟为 `1.8432 MHz / 2 / 16 = 57.6 kHz`。`ADCTIM=0x3F` 选择 1 个 setup、2 个 hold 和 32 个采样周期。IAP 以 Data Flash 零基地址操作，`IAP_TPS=round(1.8432)=2`，触发字节为 `0x5A`、`0xA5`。原厂 ISP 入口为 `IAP_CONTR=0x60`。 [STC8G 手册 §6、§8.3、§12.5.14、§15、§16、附录 M](https://www.stcmicro.com/datasheet/STC8G-en.pdf)

## 板级接线

2026-12-07 版中，U9 的 STC_5V 通过 R52 与板上 5 V 相连，也引到 H1.4 和 Key 板接口 H2.2。PB0/PB1 经 D5/D6 连至 STC UART，H1 引出 STC 端的 TX/RX。H2.1 的 KEY_ADC 连 STC P3.2，经 R56 下拉，并经 Q3 转接 T113-i GPADC0。U9 还连接主电源使能、T113-i 复位和 VCC-PD 开关电路。2026-11-22 版的对应位号为 U25、R34、H5、H7、D2/D1 和 Q1，电路相同。 [硬件归档](../../../hardware/README.md)

- STC8G1K08A DFN8 的电源引脚为 VCC/AVCC。手册 §2.3.2–2.3.3 和 §16.2.2 给出引脚和转换式 `count = 1024 × Vin / VCC`。1.19 V 基准接 ADC 第 15 通道，供测量电源。按键上拉与 STC 共用 `STC_5V`，理想 ADC 计数随电源电压同比缩放后保持不变。 [STC8G 官方手册](https://www.stcmicro.com/datasheet/STC8G-en.pdf) · [按键电阻](../../../hardware/T113_signal_allocation.csv)
- 2026-11-23 按键板改用 E12 阻值。三路上拉均为 2.2 kΩ，BCLK+、BCLK−、FUNC 加权分别为 33 kΩ、15 kΩ、6.8 kΩ，主板 R46 仍为 2.49 kΩ。穷举七个电阻各 ±1% 的 128 组组合，全松开为 333.24–342.29 计数，BCLK 双键为 183.58–189.69 计数，相邻键态最小间隔为 40.78 计数。固件 1.3 的双键窗口为 163–210，全松开窗口为 313–1023，端点均含在窗口内。边界由相邻区间的中点换算为整数计数。迟滞为 6 计数，约合 5 V 下的 29.3 mV。加迟滞后，容差计算中的最近相邻键态仍离窗口约 14.54 计数。手册未给出该封装的总误差上限。三键同按和 Key 板断开为 0。实板待复核关机和运行时的计数、窗口余量、双键手势及误触发。 [T113 并行读键](../../../docs/linux-6.18.md#c906hifi4-与-gpadc)
- 正常串口使用 R38/R39 的外部上拉。实板在 D5/D6 两侧核对电平和 `9600 8N1` 位宽，再用 T113 的 `kvmpanel-stc-power status` 验证收发。首烧与救砖用 H1 外部串口，数据线、地和供电按板级首烧接线与原厂下载器说明确认。用原厂工具写 `kvmpanel-stc8.ihx`，设置 11.0592 MHz IRC、P5.4 普通 IO、默认 UART1 引脚，关闭上电自动看门狗和下载擦除 EEPROM。
- 示波器应确认 VCC-RTC 不迟于其他电源，VCC-IO 先于 VDD-SYS/VDD-CPU 至少 2 ms，VCC-LVDS 先于 VCC-PD，释放 RESET 前所需电源已稳定超过 64 ms。PHY 的 25 MHz 参考时钟、PC1 的 PHY_RESET_N 和 RGMII 时序仍需独立验证。 [T113-i 数据手册 §5.14](../../../hardware/reference/datasheets/T113-i_Datasheet_V1.4.pdf) · [板级适配说明](../../../docs/linux-6.18.md)

## 构建与使用

在有 SDCC、makebin 和 C 编译器的 WSL 环境运行。正式窗口在 `board.h`。可用 Make 的 `BOARD_CPPFLAGS` 同时覆盖五个 `KEY_*` 宏构建诊断镜像。主机测试使用正式默认窗口。

```bash
cd /mnt/d/MyProj/KVMPanel
make -C software/firmware/stc8 all test
```

`build/stc8/` 中包含首烧用的 `.ihx`、在线升级用的 `.bin` 和内存报告 `.mem`。有固件改版时更新 `protocol.h` 里的固件版本。T113 配套使用补丁 0008 和板级 DT，UART2 为 `/dev/ttyS2`，UART0 继续作为控制台。Buildroot 的 `kvmpanel_defconfig` 启用 `kvmpanel-stc-power` 和相关补丁。 [T113 内核和 Buildroot 构建](../../../docs/development.md)

```bash
# Buildroot 已载入 kvmpanel_defconfig 时
make -C "$buildroot" O="$bout" busybox kvmpanel-stc-power

# 在已接线的 T113 上
kvmpanel-stc-power status
poweroff
```

Buildroot 正常 `poweroff` 时由 BusyBox PID 1 先请求 STC 等待，清理服务、挂载和 swap 后再通知 STC 就绪。Debian 使用 `systemctl --check-inhibitors=yes poweroff`，由 systemd 的关机钩子在清理存储后核对挂载和 swap，再向 STC 发准备和待断电命令。两种系统都由内核在设备及 syscore 关闭后经 UART2 发送最终断电帧，STC 保存 0 后断电。若 Linux 未完成确认、UART 无响应或 STC 写 Flash 失败，主轨保持供电。正式窗口的双键强关仍可用。正常重启保留供电。 [Debian 关机与模拟验证](../../os/debian/README.md#kvm-与断电)

## 在线升级

UPDATE_HOLD 接 PG11，由工具输出 3.3 V。PB10 和 PB11 接 DMIC DATA1、DATA0。完整的外部电路必须同时保持 EN_MAIN、保持 PD 和屏蔽 STC 的 Q3 对 T113 RESET 的作用，并提供释放时的确定电平。2026-12-07 Core 网表中该网络接 D2、D3、Q1 和 R36。使用前在板上验证三条保持路径。首次烧录和坏固件救砖通过外部串口。

```bash
# 仅在确认三个 HOLD 路径可用之后，在 T113 上执行
kvmpanel-stc-power update --hold-wired /path/to/kvmpanel-stc8.bin
```

工具会先提示升级期间暂停 10 s 强关，然后持续持有 PG11 的 GPIO 文件描述符和同一个独占 UART。它协商约 1500 ms 后进入原厂 ISP，在 2400 8E1 等握手，再用 57600 8E1 写入。下载器复用 [IOsetting/stc8prog](https://github.com/IOsetting/stc8prog/tree/5151cba878b99024a8b4080d9a115ff03f09b74b) 的原厂 ISP 传输实现，检查 08A 型号、EEPROM 保留选项、P5.4 普通 IO 和 IRC 频率，使用仅擦除程序区的命令，保留 Data Flash 与原有选项。升级程序与关机握手共享串口锁。Buildroot 由 BusyBox PID 1 保护普通关机和重启。Debian 的升级入口使用 systemd 关机阻止锁，正常关机与重启遵循该锁。

ROM 退出后，工具切回 9600 8N1，用新的请求确认镜像版本、持久化标志仍为 1、STC 已驱动主轨和 PD 并释放复位，随后才拉低 HOLD。出错时原进程继续持有 HOLD，可按提示向该 PID 发 `SIGUSR1` 重试同一镜像。进程被强制杀死、T113 崩溃或掉电时，GPIO 控制权随内核释放，恢复依赖外部接线和原厂下载入口。

## 离线验证

- SDCC 4.2.0 的 1.4 默认镜像使用 6582 B 程序 Flash（上限 7936 B），较 1.3 增加 547 B。栈从内部 RAM `0x6e` 开始，链接后有 146 B 栈空间，XRAM 用量为 0。已核对汇编中先读 `PCON` 和 `WDT_CONTR` 再清标志，之后才启动看门狗。编译生成的汇编已核对三个锁存值先于模式寄存器写入，以及看门狗启动时机和喂狗位置。栈空间来自链接报告。
- `make test` 使用正式窗口，覆盖电阻容差下单键和其他组合均不误触发、双键短按、一次长按强关后松手保持关闭、再次短按、强关时无 Linux ACK、上电顺序、正常关机、ISP 请求后暂停计时，以及 Data Flash 0/1 恢复、每个提交步骤中断和部分擦除测试。固件 1.4 另覆盖心跳：关机时不布防，超过 60 s 拒收，满 10 s 前保持、满 10 s 按复位、PD、主电源顺序断电且不写 Flash，放电后重新上电并报告原因，重启后需重新布防，显式解除，准备关机后解除且取消关机不会沿用旧期限，长按强关优先且不会被心跳拉起。还覆盖 `CMD_RESTART` 的拒收条件、断电式重启的断电顺序和放电后复位、保持式重启不动输出且 50 ms 后复位（期间忽略按键）、标志保留，以及三种复位原因的上报。
- 主机用伪终端模拟 STC，并用测试路径和 HOLD 桩构建的 `kvmpanel-stc-power` 验证：服务每 1 s 发送超时 10 的心跳；STC 停止应答 3 s 时，约 0.9 s 后拉起 HOLD，STC 重新接管后才释放，并恢复心跳、记录看门狗原因；运行中 `restart` 等锁后拉起 HOLD，确认接管后释放；`restart --power-cycle` 发 0；SIGTERM 后发 0 并以 0 退出。ARM 交叉编译无警告。脚本在 `build/stc-hb/`，不提交。
- T113 的完整 Buildroot `rootfs.cpio.gz` 已构建，归档内包含修改后的 BusyBox 和静态 ARM 升级程序，QEMU ARM 验证了 CLI 入口。伪终端验证了应用串口命令、旧 nonce 和坏 CRC 丢弃及接收超时。主机端以模拟 ROM 运行实际更新程序和复用的 ISP 传输代码，覆盖代码区擦除、写入 ACK 丢失、擦除选项冲突、版本错误、输出未接管及成功释放 HOLD。模拟中 Data Flash 保持原值，物理保留效果需要按目标 boot ROM 版本实测。
- Linux 6.18.64 的 `zImage` 已构建并核对了串口关机回调、GPADC 和 `adc-keys` 的链接符号。基础、DSI、组合设备树已编译并核对 UART2 和 GPADC0。实板仍需核对 ADC 量程与窗口、UART 电平与频差、上电和断电时序、PG11 的 HOLD 时序，以及真实 ISP 下的标志保留和输出接管。

Buildroot 解包并应用 ISP 补丁后，可在主机复跑模拟升级。以下命令在仓库根目录执行，`$bout` 是上面的 Buildroot 输出目录。

```bash
pkg=software/os/buildroot/package/kvmpanel-stc-power
isp=("$bout"/build/kvmpanel-stc-power-*/src)
cc -Isoftware/firmware/stc8 -I"${isp[0]}" -pthread -Wl,--wrap=ioctl \
    "$pkg/test_update.c" "$pkg/isp.c" "$pkg/update.c" \
    "${isp[0]}/stc8prog.c" "${isp[0]}/stc8db.c" -o build/stc8/test_update
build/stc8/test_update
```
