# USB0 维护升级

将电脑连接到主控的 USB0 Download/COMM 口。在 Windows 上位机中选择应用 `.tar` 或系统 `.kvs`，不需要登录板端账号。上位机先从普通 USB HID 获取本次升级凭据，板端收到最后一条 HID 回复的 ACK 后，切换到独立的 USB2 High-Speed WinUSB 维护设备。退出维护时板端重新枚举正常 USB 配置。AUX-PWR 上的 CH343K 用于串口调试。

需开启板端 USB 上位机功能（`usb.companion`）。2026-12-12 起板端信任接在 USB 上的电脑，不再要求账号、`updates` 权限或先改初始密码。应用包用 tar 格式，最大 256 MiB。系统包最大 1536 MiB，写入备用根分区，安装完成后手动重启生效。

| 操作 | 电脑在 Download/COMM 上能看到什么 |
| --- | --- |
| 手动或自动检查版本 | 当前 USB 配置继续工作 |
| 通过 USB 安装 | 键鼠、麦克风、虚拟盘等全部下线，只枚举 WinUSB 升级接口 |
| 通过网口安装 | 从接收或下载更新包到安装结束，全部 USB0 接口下线 |
| 新系统槽试启动 | 健康检查通过后重新枚举普通 USB 配置 |

升级前请在电脑上安全弹出可写虚拟盘。正常退出、取消或接收失败后，板端恢复升级前使用的配置，并重新挂回仍然可用的只读介质。AUX-PWR 的供电和独立调试串口可在此期间继续使用。

## WinUSB 协议

USB 控制器用 CRC16 校验每个数据包。升级程序另外对每个 256 KiB 数据块核对 CRC32，收齐后再核对整个文件的 SHA-256。AUX 串口的 8N1 表示 8 个数据位、无奇偶校验和 1 个停止位。 [USB-IF 数据包 CRC](https://www.usb.org/sites/default/files/crcdes.pdf)

- 高速维护设备为 `1d6b:0105`，接口类为 vendor，WinUSB 接口 GUID 为 `{4F9B0C8D-31E4-4AF6-8B32-1BE341CF3F7E}`。接口使用一对 Bulk 端点，High-Speed 的 `wMaxPacketSize` 为 512 字节。
- HID 请求方法为 `update.bulk`，不带令牌。接受时回复 `accepted: true` 和本次 `ticket`。凭据是 32 个小写十六进制字符，只用一次。主机在新设备上发 `HELLO <ticket>`，板端接受后回复 `KVMPANEL-BULK 1 READY`。连接及认证阶段共限 60 秒。
- 每条控制行用 ASCII，末尾加 LF，再用零填到 512 字节。主机发 `BEGIN app <字节数> <SHA256>` 或 `BEGIN system <字节数> <SHA256>`。大小是十进制，SHA-256 是 64 个十六进制字符。板端检查存储空间后回复 `SEND 262144`。主机也可在 `BEGIN` 前发 `CANCEL`。
- 主机每次发送最多 262144 个包文件字节，随后加 4 字节小端 IEEE CRC32，再以零填到 512 的倍数。最后一块的包文件字节数为剩余大小。WinUSB 写管道关闭 `SHORT_PACKET_TERMINATE`。板端回复 `ACK <已接收字节数>`；CRC 或填充错误时回复 `NAK <此前接收字节数>`，主机重发该块，最多共发送三次。一个声明或数据块不完整时，板端退出维护并清理临时包。数据块限时 15 秒。
- 板端核对整包、同步到存储后回复 `INSTALLING`。应用试运行通过后回复 `STC <状态> <系统参考版本> <板上版本>`，随后回复 `OK`。系统包写入成功后回复 `OK`，此时等待重启。失败回复 `ERR <原因>`。主机收到最后一条回复后发 `CLOSE`，板端最长等 2 秒再恢复普通 USB。已开始安装后断开 USB，板端会继续处理。

STC8 比对采用当前系统的 `stc8.version`，附带 `stc8.bin` 时也检查固件长度、标识和版本。`read_failed` 表示未读到 MCU 版本。其他状态为 `current`、`outdated`、`device_newer`、`no_bundled_firmware` 或 `invalid_bundle`。版本是四个十六进制字符（`0103` 表示 1.3），缺值用 `-`。比对结果可在板端执行 `/usr/sbin/kvmd --stc-update-status` 查看。

## 离线验证

在 ARM QEMU 中，模拟 USB 主机通过 USBFS 与板端的 FunctionFS 收发高速 Bulk 数据。普通 HID 申请（当时仍先登录）、凭据拒绝、半帧超时清理和 USB 配置恢复均通过。15,595,520 字节的应用测试包在 0.642 秒内完成传输、坏块重传、SHA-256 校验和暂存同步，随后通过应用试运行。

最终交付的 133,509,120 字节系统包在同一测试中传输并校验用时 5.35 秒。从 HID 登录起（当时的流程），至备用槽写入、读回并恢复普通 USB，共 81.74 秒。此时槽 1 保持活动，槽 2 等待下次重启。模拟时长不含重启，实际 Windows 枚举、SD 写入和上板总耗时待测。
