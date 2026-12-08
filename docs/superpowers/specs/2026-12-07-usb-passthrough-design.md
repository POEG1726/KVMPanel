# USB/IP 远程设备透传设计

2026-12-07。状态：待用户确认。

## 1. 目的

操作者手边的 USB 设备经网络临时接到被控 PC。首要场景是 YubiKey 的 FIDO2/U2F：在被控 PC 上登录网站或系统时触摸一次钥匙，用完即断，一次大约一分钟。之后再支持其他简单的 USB 接口。

用户决定：

- 不改硬件。USB0 只有 EP1–EP5 各一个 IN、一个 OUT，透传时临时让出非必要功能的端点，结束后恢复。
- 不追求全功能透传。键盘、鼠标、大容量存储已有 KVM 自己的替代功能，不透传。
- 统一使用 USB/IP + VHCI-HCD + libusb。Gadget 端做成模块化后端：FIDO 和其他 HID 优先用 `f_hid`，其他接口用 FunctionFS。
- 暂不做 CCID。
- 先验证 YubiKey FIDO2/U2F，再做通用接口代理。

## 2. 目标、非目标、反目标

**目标**

- 远端设备的选定接口出现在被控 PC 的现有 USB 组合里，键盘和至少一个鼠标在透传期间保持可用。
- 端点预算按 IN/OUT、传输类型和 FIFO 分开计算，不够时按固定顺序临时释放非必要功能。
- 配置切换是事务：失败时回滚到原组合。网络断开、代理退出、kvmd 重启时自动恢复原组合。

**非目标**

- CCID、等时传输（音频、摄像头）、键盘、鼠标、大容量存储类接口。
- 设备级厂商控制请求、需要设备地址或配置切换的设备（如 DFU、需要 SET_CONFIGURATION 非 1 的设备）。
- 改板、加 MCU、加 HUB。
- MCP 工具。透传需要人在钥匙旁边触摸，不给 AI 代理用。
- 在 KVM 网页里直接读本地钥匙。浏览器的 WebHID 屏蔽 FIDO 用途页，WebUSB 屏蔽 HID 和智能卡类，做不到。

**反目标**（即使功能能跑，出现以下情况也算失败）

- 透传开启、失败或断开时键盘不可用超过一次正常重新枚举的时间（约 1–2 秒）。
- 透传结束后组合没有回到透传前的状态，或已挂载的可写虚拟盘被强制拔掉。
- 透传状态被写进 `usb-applied.json`，重启后还停留在借用状态。

## 3. 约束

| 项目 | 现状 | 来源 |
|---|---|---|
| 端点 | EP1–EP5 各一个 IN、一个 OUT，任意端点可配成中断、批量或等时 | T113-i 手册 USB2.0 OTG 一节；`drivers/usb/musb/sunxi.c` 五端点表 |
| FIFO | 每个方向每个端点固定 512 B 单缓冲，共 5 KiB 加 EP0 64 B，RAM 为 8 KiB（`ram_bits=11`）。最大包长不能超过 512 B，不支持高带宽等时 | 同上。旧规格「5 个端点各配 512 B 正好吃满 8 KB」有误，已在 [应用设计](2026-11-20-kvmpanel-app-design.md) 改正 |
| 默认组合 | 键盘、相对鼠标、绝对鼠标（带遥测）、大容量存储、麦克风，共 5 IN / 1 OUT | [linux-6.18.md](../../linux-6.18.md#麦克风与-usb-音频) |
| `f_hid` 实例 | `HIDG_MINORS=4`，按 ida 分配。现有组合最多同时用 3 个（键盘、相对鼠标、绝对鼠标或独立遥测） | 6.18.64 `f_hid.c:25` |
| HID 设备识别 | kvmd 按 configfs 功能名读 `dev` 再开 `/dev/hidgN`，新增 HID 功能不会打乱现有映射 | `software/app/ipkvm/src/hardware/hid.rs` |
| FunctionFS 控制请求 | 接口和端点接收者的请求默认交给用户态；设备和其他接收者要 `FUNCTIONFS_ALL_CTRL_RECIP`；配置 0 时的请求要 `FUNCTIONFS_CONFIG0_SETUP` | 6.18.64 `f_fs.c` `ffs_func_setup`、`ffs_func_req_match` |
| FunctionFS 备用设置 | 最多 alt 0–2（`MAX_ALT_SETTINGS=2`）。函数声明的所有端点在绑定时都会占用硬件端点，不按 alt 复用 | `f_fs.c:48`、`ffs_func_set_alt` |
| FunctionFS 关闭 | ep0 被关闭时默认解绑整个 gadget，键鼠一起断开；挂载时加 `no_disconnect=1` 可改为保留功能并停止响应 | `f_fs.c` `ffs_data_closed` 及挂载参数 |
| UDC | 组合不能热增删功能，每次切换都要清空 `UDC` 后重新绑定，PC 侧整体重新枚举 | 现有 `kvmpanel-gadget` 和 `apply_usb` |
| VHCI | `attach` 只接受 `SOCK_STREAM` 套接字 | 6.18.64 `drivers/usb/usbip/vhci_sysfs.c:373` |
| 内核配置 | 板级片段未启用 USB/IP | `software/os/linux/configs/kvmpanel-gadget.fragment` |

## 4. 做法

考虑过三种：

| 做法 | 取舍 | 结论 |
|---|---|---|
| A. USB/IP 导入到 VHCI，libusb 代理把选中接口加进现有组合 | 操作者端用现成的 usbipd-win 或 Linux usbip；一套机制覆盖 FIDO 和其他简单接口；需要处理描述符转换、控制请求和端点预算 | **用户选定**，并要求模块化后端 |
| B. FIDO、CCID 各自做协议转发 | 行为完全可控，但只能透传这两类，操作者端要自己写并维护 Windows 和 Linux 客户端 | 不采用 |
| C. USB/IP + raw-gadget 整机代理 | 最通用，但 raw-gadget 独占 UDC，透传期间键鼠断开 | 不采用 |

## 5. 设计

### 5.1 数据流

```
操作者电脑                     KVM（T113-i）                                被控 PC
YubiKey ── usbipd ══TCP══▶ kvmd 导入 ─▶ vhci_hcd ─▶ libusb ─▶ 代理进程 ─▶ f_hid / FunctionFS ─▶ USB0
                                          （本机 USB 栈）            （同一个 configfs 组合，键鼠照常）
```

- **连接方向**（Claude 的决定）：KVM 主动连接操作者给出的 `host:port`（默认 3240）。操作者在 Tailscale 内，或用 `ssh -R 3240:127.0.0.1:3240 <kvm>` 把自己的 usbipd 反向映射到 KVM 本机。USB/IP 没有认证和加密，文档里推荐 SSH 隧道，不推荐在局域网直接暴露 usbipd。
- **导入**（Claude 的决定）：kvmd 用 Rust 实现 `OP_REQ_DEVLIST` 和 `OP_REQ_IMPORT`，握手后打开 `SO_KEEPALIVE` 和 `TCP_USER_TIMEOUT`（暂定 10 s），再把套接字写给 `/sys/devices/platform/vhci_hcd.0/attach`。不依赖 Debian 的 `usbip` 工具，方便控制超时和错误。
- **防止本机驱动抢接口**：导入前把 VHCI 根集线器的 `interface_authorized_default` 设为 0。设备配置后只授权选中的接口，其余接口保持未授权，例如 YubiKey 的 OTP 键盘接口不会在 KVM 上生成输入设备。代理用 libusb 认领选中接口，必要时先卸下内核驱动。具体做法由实现者按实测选定。

### 5.2 模块化后端

一个独立进程 `kvmpanel-usbproxy`（Rust，libusb 用 `rusb`），由 kvmd 启动和监视。崩溃不影响 kvmd。进程内按接口选择后端：

| 后端 | 用于 | gadget 侧 | 说明 |
|---|---|---|---|
| `hid` | HID 类接口，FIDO 优先 | configfs `hid.pt<N>`，从远端复制报告描述符、`report_length`（取 IN/OUT 最大包长）、`interval`；有 OUT 端点就 `no_out_endpoint=0` | 中断 IN/OUT 数据在 libusb 和 `/dev/hidgN` 之间搬运。SET_REPORT 从 `read()` 取出转发，GET_REPORT 用 6.18 的 `GADGET_HID_READ_GET_REPORT_ID`/`GADGET_HID_WRITE_GET_REPORT` 转发 |
| `ffs` | 其他中断、批量接口 | configfs `ffs.pt<N>`，挂载 FunctionFS 时加 `no_disconnect=1` | 用远端的接口、类描述符和端点描述符生成 FunctionFS 描述符和字符串；接口和端点接收者的控制请求转发到远端；按需要打开 `FUNCTIONFS_ALL_CTRL_RECIP` |
| 拒绝 | 等时、键盘或鼠标 boot 接口、大容量存储、CCID、超过 512 B 的端点、需要 alt > 2 的接口 | — | 在网页上列出并说明原因 |

- **HID 实例不够时**（Claude 的决定）：`HIDG_MINORS` 剩余不足时，HID 接口改走 `ffs` 后端（FunctionFS 可以带 HID 类描述符，并通过接口请求回答报告描述符）。不改内核的 `HIDG_MINORS`。FIDO 验证阶段只占 1 个实例，现有组合下够用。
- **接口和端点映射**：代理记录远端接口号、端点地址与 gadget 侧接口号、端点地址的对应关系。控制请求里的 `wIndex` 按这张表换回远端编号，FunctionFS 用 `FUNCTIONFS_VIRTUAL_ADDR` 时同样处理。
- **描述符**：只取远端当前配置里的选中接口。保留类描述符；IAD 只在选中的接口组完整时保留。字符串按需要重新编号。
- **速度换算**：gadget 固定以高速连接 PC，远端设备可能是全速（YubiKey 就是全速）。全速中断端点的 `bInterval` 以毫秒计，高速以 2^(n−1) 个微帧计，生成高速描述符时要换算，例如全速 1 ms 对应高速 `bInterval=4`。`f_hid` 的 `interval` 属性把同一个原始值写进 FS 和 HS 两套描述符，按高速编码填写。FunctionFS 的 FS 和 HS 两套描述符分别生成。

### 5.3 端点预算

kvmd 和网页共用一个预算函数。资源分开算：

- **IN 端点**和**OUT 端点**：各 5 个。每个非零端点按方向占 1 个，不区分类型。
- **传输类型**：中断和批量可以透传；等时一律拒绝。高速中断端点的 `wMaxPacketSize` 中附加事务位不为 0 的拒绝。
- **FIFO**：每个端点的最大包长不能超过 512 B。现有表下不需要再算总量，但预算函数把 FIFO 作为独立的一项检查，以后改 FIFO 表时只改这一处。
- **HID 实例**：`f_hid` 实例数不能超过 4。
- 预算不够时，按以下顺序**临时**释放，直到够用（Claude 的决定，用户可调整）：
  1. 麦克风（1 IN）
  2. USB 串口（2 IN、1 OUT）
  3. 虚拟网卡（2 IN、1 OUT）
  4. 合并两个鼠标（省 1 IN；BIOS 可能不认，系统里正常）
  5. 大容量存储（1 IN、1 OUT）：只有三个 LUN 都没挂镜像，或全部只读时才释放；有可写镜像时停止释放并报错
- 键盘和至少一个鼠标**永不释放**。按上面顺序全部释放后仍不够，就拒绝连接并说明还差多少。
- 网页在连接前显示将要释放的功能，由操作者确认后才开始切换。

FIDO 的典型情况：YubiKey 的 FIDO 接口有一个中断 IN 和一个中断 OUT，各 64 B。默认组合释放麦克风后为 5 IN / 2 OUT，够用。

### 5.4 事务式切换

kvmd 里新增一个透传会话，状态为 `idle → planning → switching → active → restoring → idle`，任何一步失败都进入 `restoring`。

1. **规划**：在 USB 切换锁内读当前已应用组合，作为快照（只在内存和 `/run` 里，不写 `usb-applied.json`）。导入设备、读描述符、算预算和释放计划，等待确认。
2. **切换**：停止音频桥和要释放的功能，`kvmpanel-gadget stop`。`kvmpanel-gadget start` 新增透传参数：创建 `hid.pt*`、`ffs.pt*` 功能，挂载 FunctionFS，**等待代理写完描述符**（就绪文件或超时）后才写 `UDC`。
3. **确认**：写 `UDC` 成功即提交。`/sys/class/udc/<udc>/state` 是否到 `configured` 只在界面上显示，不作为失败条件，因为被控 PC 可能关机或休眠。
4. **失败回滚**：任何一步出错就停代理、卸载 VHCI 端口，用快照重新应用原组合（复用现有 `apply_usb` 的回滚方式）。
5. **结束或断开**：操作者点断开、TCP 断开或超时、VHCI 端口消失、代理退出，都走同一条恢复路径：停代理 → 卸载 VHCI → 用快照恢复原组合 → 重新启动音频桥 → 发 `usb_reenumerated` 事件。
6. **kvmd 重启或崩溃**：启动时如果发现 configfs 里有 `pt` 功能或 `/run` 里有会话快照，按快照恢复原组合，不尝试接回透传。
7. **维护模式用的组合记录**：`kvmpanel-gadget start` 会把当前组合写进 `/run` 下的 profile，供升级程序恢复。透传期间这份记录必须保持透传前的组合，不能写入 `pt` 功能。
8. **互斥**：透传期间禁止普通的「USB 功能 → 应用」、维护模式和升级切换，返回明确的错误码；反过来，维护模式进行中不能开始透传。

不自动重连（Claude 的决定）：断开后直接恢复原组合，操作者需要时再连一次。FIDO 的使用时间很短，自动重连增加的复杂度不值得。

### 5.5 界面和接口

- 网页「USB 功能」页新增「远程 USB 设备」区：填地址 → 列出对方导出的设备 → 选设备后列出接口（可透传的勾选，不支持的灰显并写原因）→ 显示端点占用和将释放的功能 → 连接 / 断开。连接期间顶部显示一条状态。
- HTTP 接口和 WebSocket 事件加入 `software/app/api` 的 OpenAPI 和 Mock，权限沿用 USB 配置的权限键。
- Dashboard 和 Windows 上位机本次不改。

### 5.6 内核和系统

- 板级内核片段加 `CONFIG_USBIP_CORE`、`CONFIG_USBIP_VHCI_HCD`（端口数用默认值即可）。QEMU 片段同步。
- 代理用 `rusb` 的 `vendored` 特性把 libusb 静态链接进去，和 kvmd 一样是静态 ARM 程序，Debian 镜像不需要另装 libusb 包。
- `kvmpanel-gadget` 的预算计算改为调用与 kvmd 相同规则的输入（透传接口的 IN/OUT 数和 HID 实例数由 kvmd 传入），脚本仍做最后一道上限检查。

## 6. 验证

| 阶段 | 内容 | 环境 |
|---|---|---|
| 单元 | 预算函数（含释放顺序、可写 LUN 阻止、HID 实例上限、等时和大包拒绝）、描述符转换、接口映射、USB/IP 握手解析；网页和 Mock 的预算与 Rust 一致 | WSL、Mock、网页测试 |
| 软件端到端 | 用开源的 USB/IP 虚拟 FIDO 服务器（如 bulwarkid/virtual-fido）作为远端；QEMU 内 `dummy_hcd` 做 UDC；来宾里用 libfido2 的 `fido2-token -L`、`fido2-cred` 完成注册和断言 | ARM QEMU |
| 事务和恢复 | 切换中途杀代理、断 TCP、杀 kvmd、可写 LUN 阻止释放，确认组合都恢复到快照，键盘在每一步之后可用 | ARM QEMU |
| 实板 | 开发 PC 同时当操作者和被控 PC：usbipd-win 导出 YubiKey，KVM 导入后接回同一台 PC，在 Windows 浏览器上完成 WebAuthn 注册和登录，并测 U2F；记录切换和恢复时间 | 实板 |
| 通用接口 | FIDO 通过后，再用一个批量接口设备（例如 CH343 串口或 FTDI 类设备的厂商接口）验证 `ffs` 后端 | QEMU 后实板 |

代码落地、构建、模拟和实板结果分别记录。

## 7. 留给实现者

- `interface_authorized_default` 与 libusb 认领的具体配合，以及 YubiKey 在 Linux 上被 usbhid 认领时的处理。
- FunctionFS 描述符的 FS/HS 两套生成细节和字符串表格式。
- 代理与 kvmd 之间的控制协议（启动参数、就绪通知、退出原因）。
- `TCP_USER_TIMEOUT` 的具体数值，以实测的断网恢复时间为准。
- 被控 PC 是 Windows 时，同一 VID/PID 下接口集合变化引起的驱动缓存问题；必要时透传组合用不同的 `bcdDevice`。
