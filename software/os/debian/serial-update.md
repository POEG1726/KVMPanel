# AUX-PWR / DBG 串口升级

Windows 上位机通过 USB2 上的 CH343K 接入 Debian 的 UART0。先在首次启动时设置系统 root 密码。升级时，上位机使用正式 Debian 镜像的 4,000,000 baud（8N1，无流控），在标准 Debian `login:` 和 `Password:` 提示下登录 `root`，再向前台 shell 发送 `exec /usr/sbin/kvmd --serial-update`。接收程序沿用登录时的波特率。升级使用现有 Debian root 密码，无需网络或运行中的 `kvmd` 服务。

应用包使用现有 `.tar` 格式，最大 256 MiB，包含 `kvmd`、`panel` 和 `web/index.html`。升级执行现有应用校验、重启与回滚。Debian 副屏服务随 `kvmd` 重启，应用试运行定稿后选择该版本的 `panel`；首装镜像使用系统自带的副屏程序。系统包使用 `.kvs` 格式，最大 1536 MiB，由与网页共用的系统安装器校验并写入。系统包成功后需单独正常重启。应用与系统升级均在写入前校验串口传输，包不带发布者签名，应选用可信来源的包。

### 传输协议

控制行是 ASCII，以 LF 结束，接收方也接受 CRLF 输入。主机在开始前跳过 shell 输出，收到完整的 `KVMPANEL-UPDATE 1 READY` 行才继续。

1. 主机发送 `BEGIN app <字节数> <SHA256>` 或 `BEGIN system <字节数> <SHA256>`，其中大小为不带符号的十进制数，SHA-256 为 64 个十六进制字符。板端预留临时文件空间并返回 `SEND 4096`。
2. 主机发送最多 4096 个包文件原始字节，最后一块为剩余大小。每块末尾加 4 字节小端 IEEE CRC32（反射多项式 `0xedb88320`，初值及末尾异或 `0xffffffff`）。板端每次只接收一块。校验通过时回复 `ACK <累计已接收字节数>`。校验失配，或 UART 驱动报告该块存在帧、校验、断点或溢出错误时，回复 `NAK <累计已接收字节数>`，主机从该偏移重发当前块，最多合计三次尝试。
3. 最后一块的 ACK 后，板端核对 SHA-256、同步临时文件并识别包类型。随后回复 `INSTALLING` 并调用安装器。应用试运行通过时，先回复 `STC <状态> <系统参考版本> <板上版本>`，再回复 `OK`。系统包只回复 `OK`，表示已写入并等待重启。`ERR <原因>` 结束本次升级，原因包括 `header`、`size`、`busy`、`storage`、`receive`、`checksum`、`package`、`install`、`timeout` 或 `cancelled`。板端诊断可通过 `journalctl -t kvmpanel-serial-update` 查看。

板端给命令行和每个数据块各 30 秒。中途拔线或取消时停止发送，等待板端退出并重新出现登录提示，再从头升级。若没有收到 ACK 或 NAK，当前帧的边界可能已丢失，重连后重新上传。收到 `INSTALLING` 后，安装由板端继续，断开串口后从系统或应用升级状态核对结果。请勿在写入过程中切断供电。

传输阶段临时独占 UART0 并使用 raw 模式，内核常规日志继续进 journal，紧急日志仍可输出到控制台。串口退出时清空残留的二进制输入、恢复终端设置及内核控制台级别。若进程被强行终止，`serial-getty@ttyS0.service` 在关闭登录时恢复日志并重新接管串口。

### STC8 版本

应用包试运行通过后、系统包重启确认后，板端从 UART2 读取 STC8 版本，与当前系统的 `stc8.version` 比较。用于更新 STC8 的系统包可以附带 `stc8.bin`，附带时检查其长度、固件标识和版本。控制行状态为 `current`、`outdated`、`device_newer`、`read_failed`、`no_bundled_firmware` 或 `invalid_bundle`，其中 `no_bundled_firmware` 用于没有版本信息的旧系统。版本为四个十六进制字符（`0103` 对应 1.3），缺值用 `-`。可通过网页升级页面或在板端运行 `/usr/sbin/kvmd --stc-update-status` 查看保存的结果。检查只读取版本，STC8 显示为旧版时仍可继续使用现有应用或系统。
