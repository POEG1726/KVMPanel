# USB/IP 远程设备透传实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 操作者电脑上的 USB 设备（先做 YubiKey FIDO2/U2F）经 USB/IP 导入 KVM，由代理进程加入现有 USB0 组合，键鼠照常工作，断开或失败时恢复原组合。

**Architecture:** 纯协议和计算放 kvmd 库（`usbip`、`usbdesc`、预算释放计划）；系统和 libusb 相关的导入、VHCI、数据搬运放独立进程 `kvmpanel-usbproxy`；kvmd 的透传会话负责状态机、事务式切换、恢复和 HTTP 接口；`kvmpanel-gadget` 按 `PASSTHROUGH_DIR` 里的文件创建 `hid.pt*`、`ffs.pt*` 功能。

**Tech Stack:** Rust（kvmd crate，`rusb` 0.9 `vendored` 静态链接 libusb）、POSIX sh（gadget 脚本）、Linux 6.18 usbip-vhci、configfs `f_hid`/FunctionFS、React/TypeScript（网页）、Mock（TypeScript）。

**Spec:** [docs/superpowers/specs/2026-12-07-usb-passthrough-design.md](../specs/2026-12-07-usb-passthrough-design.md)

## Global Constraints

- USB0 上限：IN 5、OUT 5；单端点最大包长 ≤ 512 B；`f_hid` 实例 ≤ 4（`HIDG_MINORS=4`）。
- 释放顺序固定：`microphone` → `acm` → `net` → `mouse_merge` → `storage`。键盘和鼠标永不释放。`storage` 只有在当前没有挂载镜像且没有导出共享盘时才释放（即现有 `Storage::with_gadget_args(false, …)` 不会返回 `in_use`）。
- 透传状态不写 `usb-applied.json`，也不改 `config.json`。
- 等时端点、boot 键盘/鼠标接口（class 3、subclass 1、protocol 1/2）、class 0x08、0x0B、0x01、0x0E、0x09、最大包长 > 512 或带高带宽附加事务位的接口一律拒绝。
- 断开后不自动重连。
- 不做 MCP 工具，不改 Dashboard 和 Windows 上位机。
- 提交身份用仓库配置，不加 AI 署名。

## Review Focus

1. 透传切换中途代理崩溃：组合必须回到快照，键盘可用。→ Task 8 `proxy_exit_during_switch_restores_snapshot`。
2. kvmd 在透传期间被杀后重启：启动时恢复原组合并卸下 VHCI 端口。→ Task 8 `startup_restores_leftover_passthrough`。
3. 透传期间点「USB 功能 → 应用」或开始维护：返回 409 `passthrough_active`，组合不变。→ Task 8 `apply_usb_is_refused_while_passthrough_is_active`。
4. 挂着可写虚拟盘时预算不够：不得释放存储，返回 `endpoints_full` 并给出缺口。→ Task 3 `storage_in_use_is_never_released`。
5. 全速 YubiKey 的 1 ms 中断间隔：高速描述符 `interval` 必须为 4，而不是原样的 1。→ Task 2 `full_speed_interval_maps_to_high_speed_encoding`。

---

## 文件结构

| 文件 | 职责 |
|---|---|
| `software/app/ipkvm/src/usbip.rs` | USB/IP v1.1.1 报文编解码（纯函数，大端） |
| `software/app/ipkvm/src/usbdesc.rs` | 原始描述符解析、接口分类、高速间隔换算、`f_hid` 属性、FunctionFS v2 描述符 |
| `software/app/ipkvm/src/passthrough/budget.rs` | 透传资源需求、HID 实例计数、释放计划 |
| `software/app/ipkvm/src/passthrough.rs` | 会话状态机、事务、恢复、HTTP 路由 |
| `software/app/ipkvm/src/bin/kvmpanel-usbproxy/main.rs` | 代理入口和 kvmd 之间的 JSON 行协议 |
| `software/app/ipkvm/src/bin/kvmpanel-usbproxy/vhci.rs` | VHCI 端口选择、attach/detach、接口授权 |
| `software/app/ipkvm/src/bin/kvmpanel-usbproxy/pump.rs` | `f_hid` 与 libusb 之间的数据搬运；之后加 FunctionFS |
| `software/app/ipkvm/examples/usbip_fake_fido.rs` | 测试用 USB/IP 服务器，模拟一个 CTAPHID 设备 |
| `software/os/buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget` | 读 `PASSTHROUGH_DIR` 创建透传功能 |
| `software/os/linux/qemu-passthrough-init.sh`、`qemu-passthrough-smoke.sh` | QEMU 端到端 |
| `software/app/api/openapi.yaml`、`mock/src/routes/passthrough.ts` | 接口契约和 Mock |
| `software/app/web/src/settings/RemoteUsb.tsx` | 网页「远程 USB 设备」区 |

---

### Task 1: USB/IP 报文编解码

**Files:**
- Create: `software/app/ipkvm/src/usbip.rs`
- Modify: `software/app/ipkvm/src/lib.rs`（`pub mod usbip;`）

**Interfaces:**
- Produces:
  - `pub const VERSION: u16 = 0x0111;`
  - `pub struct ExportedDevice { pub path: String, pub busid: String, pub busnum: u32, pub devnum: u32, pub speed: u32, pub id_vendor: u16, pub id_product: u16, pub bcd_device: u16, pub class: u8, pub subclass: u8, pub protocol: u8, pub configuration_value: u8, pub num_configurations: u8, pub num_interfaces: u8, pub interfaces: Vec<(u8,u8,u8)> }`（`Serialize`）
  - `pub fn devlist_request() -> [u8; 8]`；`pub fn parse_devlist_reply(r: &mut impl Read) -> io::Result<Vec<ExportedDevice>>`
  - `pub fn import_request(busid: &str) -> io::Result<[u8; 40]>`（busid > 31 字节返回 `InvalidInput`）；`pub fn parse_import_reply(r: &mut impl Read) -> io::Result<ExportedDevice>`（`interfaces` 为空，status ≠ 0 返回错误）
  - `pub struct UrbHeader { pub command: u32, pub seqnum: u32, pub devid: u32, pub direction: u32, pub ep: u32 }`；`pub enum Urb { Submit { h: UrbHeader, flags: u32, length: u32, start_frame: i32, packets: i32, interval: i32, setup: [u8; 8], data: Vec<u8> }, Unlink { h: UrbHeader, unlink_seqnum: u32 } }`；`pub fn read_urb(r: &mut impl Read) -> io::Result<Urb>`（OUT 方向的 SUBMIT 读取 `length` 字节数据；等时包描述符直接报 `Unsupported`）；`pub fn ret_submit(h: &UrbHeader, status: i32, data: &[u8]) -> Vec<u8>`；`pub fn ret_unlink(h: &UrbHeader, status: i32) -> Vec<u8>`（服务器侧，供 Task 6 使用）

报文布局按内核 `Documentation/usb/usbip_protocol.rst`：操作头 `version u16, code u16, status u32`；`OP_REQ_DEVLIST 0x8005`、`OP_REP_DEVLIST 0x0005`、`OP_REQ_IMPORT 0x8003`、`OP_REP_IMPORT 0x0003`；设备结构 312 字节（path 256、busid 32 后接 busnum…bNumInterfaces），DEVLIST 中每个设备后跟 `bNumInterfaces` 个 4 字节接口（class、subclass、protocol、padding）；URB 头 48 字节，命令 1 SUBMIT、2 UNLINK、3 RET_SUBMIT、4 RET_UNLINK。

- [ ] **Step 1: 写失败测试**（`usbip.rs` 内 `#[cfg(test)]`）
  - `devlist_request_bytes`：`== [0x01,0x11,0x80,0x05,0,0,0,0]`
  - `parse_devlist_with_one_yubikey`：手工拼一份回复（1 个设备，busid `"1-1"`，`1050:0407`，speed 2，3 个接口 `(3,1,1)(3,0,0)(11,0,0)`），断言字段和接口列表。
  - `import_rejects_long_busid`：32 字节 busid 返回 `InvalidInput`。
  - `import_reply_with_error_status_fails`：status = 1 返回错误。
  - `submit_out_reads_payload_and_ret_submit_round_trips`：SUBMIT OUT ep 2 长度 64 读出 64 字节数据；`ret_submit` 输出长度 48 + IN 数据长度，`actual_length` 字段正确。
- [ ] **Step 2: 运行** `wsl -e bash -lc 'cd /mnt/d/MyProj/KVMPanel/software/app/ipkvm && cargo test --lib usbip'`，预期编译失败或测试失败。
- [ ] **Step 3: 实现上述函数。**
- [ ] **Step 4: 再运行同一命令**，预期全部通过；`cargo clippy --lib -- -D warnings` 无新告警。
- [ ] **Step 5: 提交** `feat(kvmd): USB/IP wire format`

### Task 2: 描述符解析与后端分类

**Files:**
- Create: `software/app/ipkvm/src/usbdesc.rs`
- Modify: `software/app/ipkvm/src/lib.rs`（`pub mod usbdesc;`）

**Interfaces:**
- Produces:
  - `pub enum Speed { Low, Full, High }`（`Serialize`，小写）；`pub fn speed_from_usbip(v: u32) -> Option<Speed>`（1/2/3）
  - `pub struct Endpoint { pub address: u8, pub attributes: u8, pub max_packet: u16, pub interval: u8 }`，方法 `is_in()`、`kind() -> Transfer`（`Control|Iso|Bulk|Interrupt`）
  - `pub struct AltSetting { pub alt: u8, pub class: u8, pub subclass: u8, pub protocol: u8, pub endpoints: Vec<Endpoint>, pub extra: Vec<u8> }`（`extra` 为接口描述符之后、第一个端点之前的类描述符原样字节）
  - `pub struct Interface { pub number: u8, pub alts: Vec<AltSetting> }`
  - `pub fn parse_config(raw: &[u8]) -> io::Result<Vec<Interface>>`（输入为完整配置描述符，`wTotalLength` 截断；IAD 忽略）
  - `pub enum Backend { Hid, Ffs }`；`pub struct Verdict { pub backend: Option<Backend>, pub reason: Option<&'static str>, pub endpoints_in: u8, pub endpoints_out: u8 }`；`pub fn classify(i: &Interface) -> Verdict`
    - 拒绝原因字符串固定：`"isochronous"`、`"boot_keyboard_or_mouse"`、`"mass_storage"`、`"smart_card"`、`"audio_video"`、`"hub"`、`"packet_too_large"`、`"too_many_alt_settings"`（alt 数 > 3）、`"no_endpoints"`（没有任何非零端点的接口，例如只有控制的）
    - class 3 且只有 alt 0、恰有一个中断 IN、最多一个中断 OUT → `Hid`；其他可透传的 → `Ffs`
    - `endpoints_in/out` 为所有 alt 中不同端点地址的个数
  - `pub fn high_speed_interval(speed: Speed, ep: &Endpoint) -> u8`：高速设备原样；全速、低速按毫秒换成 2^(n−1) 微帧，取 2^(n−1) ≤ 8×bInterval 的最大 n，限制在 1..=16
  - `pub struct HidAttrs { pub subclass: u8, pub protocol: u8, pub report_length: u16, pub no_out_endpoint: bool, pub interval: u8, pub report_desc: Vec<u8> }`；`pub fn hid_attrs(speed: Speed, i: &Interface, report_desc: Vec<u8>) -> HidAttrs`（`report_length` 取 IN/OUT 最大包长较大者）
  - `pub fn ffs_descriptors(speed: Speed, i: &Interface) -> Vec<u8>`：FunctionFS v2（magic 3，flags `HAS_FS_DESC|HAS_HS_DESC`，小端），FS 和 HS 两套，接口号从 0 开始，端点地址保留原值；`pub fn ffs_strings() -> Vec<u8>`（magic 2，0 个字符串、0 种语言）

- [ ] **Step 1: 写失败测试**
  - `yubikey_interfaces_classify`：用 YubiKey 5 NFC 的配置描述符（测试里写成字节数组：接口 0 OTP 键盘 boot、接口 1 FIDO HID `3/0/0` 中断 IN 0x84 和 OUT 0x04 各 64 B bInterval 1、接口 2 CCID class 0x0B 两个批量端点）。断言接口 0 `boot_keyboard_or_mouse`、接口 1 `Hid` 且 in 1 out 1、接口 2 `smart_card`。
  - `full_speed_interval_maps_to_high_speed_encoding`：FS 1 ms → 4；FS 10 ms → 7；FS 255 ms → 11；HS 4 → 4。
  - `iso_endpoint_is_rejected`、`packet_over_512_is_rejected`、`high_bandwidth_bits_rejected`（HS 中断 `max_packet = 0x0840`）
  - `vendor_bulk_interface_uses_ffs`：class 0xFF 批量 IN/OUT 各 512 → `Ffs`，in 1 out 1。
  - `hid_attrs_for_fido`：report_length 64、no_out_endpoint false、interval 4、report_desc 原样。
  - `ffs_descriptors_header`：magic 3、长度字段等于总长、fs_count 和 hs_count 都等于 1+端点数；HS 的 bInterval 为换算值。
- [ ] **Step 2: 运行** `cargo test --lib usbdesc`，预期失败。
- [ ] **Step 3: 实现。**
- [ ] **Step 4: 运行通过，clippy 无新告警。**
- [ ] **Step 5: 提交** `feat(kvmd): parse and classify passthrough interfaces`

### Task 3: 透传预算与释放计划

**Files:**
- Create: `software/app/ipkvm/src/passthrough/budget.rs`（Task 8 之前先由 `src/passthrough.rs` 只含 `pub mod budget;`）
- Modify: `software/app/ipkvm/src/lib.rs`（`pub mod passthrough;`）

**Interfaces:**
- Consumes: `crate::config::usb_budget(&Value) -> Value`（已有，返回 `{"in","out",…}`）
- Produces:
  - `#[derive(Default, Clone, Copy, Serialize)] pub struct Need { pub r#in: u8, pub out: u8, pub hid: u8 }`
  - `pub fn hid_instances(usb: &Value) -> u8`：与 `kvmpanel-gadget` 一致：键盘 1；合并鼠标（相对、绝对、合并同时为真）1，否则相对 1 + 绝对 1；独立遥测（`telemetry||companion` 且无绝对鼠标）1
  - `#[derive(Serialize)] pub struct Plan { pub usb: Value, pub released: Vec<&'static str> }`
  - `#[derive(Serialize)] pub struct Missing { pub in_missing: u8, pub out_missing: u8, pub hid_missing: u8 }`
  - `pub fn plan(usb: &Value, need: Need, storage_free: bool) -> Result<Plan, Missing>`：先看原组合是否够；不够就按全局顺序逐项尝试，每项只在它当前开着且能减少占用时执行（`mouse_merge` 的含义是把 `mouse_merge` 设为 true，只在相对、绝对都开着且未合并时执行；`net` 释放时设 `net=false`）；够了立即返回；全部试完仍不够返回缺口（基于全部可释放项都释放后的组合）

- [ ] **Step 1: 写失败测试**
  - `default_profile_releases_microphone_for_fido`：默认组合（键盘、相对、绝对、遥测、存储、麦克风）+ Need{1,1,1} → released `["microphone"]`，`usb.microphone == false`。
  - `fits_without_release`：关了麦克风的组合 + Need{1,1,1} → released 为空。
  - `storage_in_use_is_never_released`：组合含存储且 `storage_free=false`，Need{3,1,0} → `Err`，`in_missing ≥ 1`，并断言任何返回里 `usb.storage` 仍为 true。
  - `merge_frees_an_in_and_a_hid_instance`：键盘+相对+绝对+存储+麦克风+ACM 关、Need{2,1,1} → 释放 microphone 后仍差 1，再释放 mouse_merge → 成功，released `["microphone","mouse_merge"]`。
  - `hid_limit_counts`：`hid_instances` 对默认组合为 3、合并后为 2、只有键盘和遥测时为 2。
  - `keyboard_and_mice_are_never_touched`：对 2^n 种开关组合和若干 Need，断言返回组合的 `keyboard`、`mouse_rel`、`mouse_abs` 与输入相同。
- [ ] **Step 2: 运行** `cargo test --lib passthrough::budget`，预期失败。
- [ ] **Step 3: 实现。**
- [ ] **Step 4: 运行通过。**
- [ ] **Step 5: 提交** `feat(kvmd): passthrough endpoint budget and release plan`

### Task 4: gadget 脚本支持透传功能

**Files:**
- Modify: `software/os/buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget`
- Test: `software/app/ipkvm/tests/gadget.rs`

**Interfaces:**
- Produces（目录约定，Task 7 写、本脚本读）：`$PASSTHROUGH_DIR/endpoints` 一行 `IN OUT`；`$PASSTHROUGH_DIR/hid.ptN/{subclass,protocol,report_length,no_out_endpoint,interval,report_desc}`（`report_desc` 为二进制）；`$PASSTHROUGH_DIR/ffs.ptN/`（存在即创建 FunctionFS 实例，代理写完描述符后创建 `$PASSTHROUGH_DIR/ffs.ptN/ready`）。

行为：
- `budget` 和 `start` 在设置了 `PASSTHROUGH_DIR` 时把 `endpoints` 的值加进 IN/OUT，输出行改为 `USB0 endpoints: IN a/5, OUT b/5` 不变格式；HID 实例（现有 + `hid.pt*` 个数）> 4 时 `fail "HID instance budget exceeded"`。
- `start` 在其他功能之后创建透传功能：`hid.ptN` 复制属性文件；`ffs.ptN` 创建实例后 `mount -t functionfs -o no_disconnect=1 ptN /run/kvmpanel-ffs/ptN`，绑定 UDC 前最多等 5 s 的 `ready`，超时失败（走现有 EXIT trap 清理）。
- 设置了 `PASSTHROUGH_DIR` 时不写 `/run/kvmpanel-gadget.profile`。
- `remove_gadget` 在删功能前卸载 `/run/kvmpanel-ffs/*` 的挂载。

- [ ] **Step 1: 写失败测试** `passthrough_endpoints_count_in_the_script_budget`：建临时目录写 `endpoints` 为 `1 1`、`hid.pt0/` 一个，默认开关运行 `sh kvmpanel-gadget budget`，断言输出 `IN 6/5, OUT 2/5` 且退出码非 0；`MICROPHONE=0` 时输出 `IN 5/5, OUT 2/5` 且成功；再加 `hid.pt1`、`hid.pt2`，断言失败信息含 `HID instance budget exceeded`。
- [ ] **Step 2: 运行** `cargo test --test gadget passthrough`，预期失败。
- [ ] **Step 3: 修改脚本。**
- [ ] **Step 4: 运行 `cargo test --test gadget` 全部通过；`shellcheck` 该脚本无新告警。**
- [ ] **Step 5: 提交** `feat(os): gadget script builds passthrough functions`

### Task 5: 内核配置与打包

**Files:**
- Modify: `software/os/linux/configs/kvmpanel-gadget.fragment`（`CONFIG_USBIP_CORE=y`、`CONFIG_USBIP_VHCI_HCD=y`）、`software/os/linux/configs/qemu-gadget.fragment`（同上）
- Modify: `software/app/ipkvm/Cargo.toml`（`rusb = { version = "0.9", features = ["vendored"] }`），`Cargo.lock`
- Modify: `software/os/buildroot/package/kvmd/kvmd.mk`（`--bin kvmpanel-usbproxy` 并安装到 `/usr/sbin`）、`software/os/debian/build-image.sh`（输入检查并安装）

- [ ] **Step 1:** 改片段，`make olddefconfig` 后 `grep USBIP .config` 两项为 `y`。
- [ ] **Step 2:** 加依赖和占位 `src/bin/kvmpanel-usbproxy/main.rs`（`fn main() { std::process::exit(2) }`），WSL `cargo build --target armv7-unknown-linux-musleabihf --release --bin kvmpanel-usbproxy`（用 Buildroot 的 `TARGET_CC` 环境）成功，`file` 显示静态 ARM ELF。
- [ ] **Step 3: 提交** `build: enable USB/IP VHCI and package kvmpanel-usbproxy`

### Task 6: 测试用 USB/IP 假 FIDO 服务器

**Files:**
- Create: `software/app/ipkvm/examples/usbip_fake_fido.rs`

**Interfaces:**
- Consumes: Task 1 的 `kvmd::usbip`
- Produces: `cargo run --example usbip_fake_fido -- --listen 127.0.0.1:3240`；导出 busid `1-1`，`1050:0407`，全速，单配置单接口：HID `3/0/0`，FIDO 报告描述符（用途页 0xF1D0，用途 1，64 B 输入和输出），中断 IN 0x81、OUT 0x01，64 B，bInterval 1。

行为：
- 处理 DEVLIST、IMPORT；IMPORT 后循环 `read_urb`。
- EP0：GET_DESCRIPTOR（设备、配置、字符串 0/1/2、HID 报告 0x22）、SET_CONFIGURATION、SET_IDLE（返回 0）、其他请求返回 `-EPIPE`（-32）。
- 中断 OUT 收到 CTAPHID 帧后排队应答：`INIT`（cmd 0x86）回 17 字节负载（原 8 字节 nonce、新 CID `0x01020304`、协议版本 2、版本 5.4.3、能力 0x05）；`PING`（0x81）原样回送（单帧即可）；中断 IN 请求在有应答时立即回，没有时挂起直到 UNLINK 或有新应答。
- UNLINK 回 `RET_UNLINK` status `-ECONNRESET`（-104），已完成的回 0。

- [ ] **Step 1: 写集成测试** `software/app/ipkvm/tests/usbip_fake.rs`：起 example 子进程（`env!("CARGO_BIN_EXE_…")` 不适用于 example，测试里用 `cargo` 预先构建的路径 `target/debug/examples/usbip_fake_fido`），用 `kvmd::usbip` 做 DEVLIST 断言 1 个设备，IMPORT 后发 GET_DESCRIPTOR 设备描述符断言 `idVendor`，再发 INIT 帧并读 IN 断言 nonce 回显。
- [ ] **Step 2: 运行** `cargo build --example usbip_fake_fido && cargo test --test usbip_fake`，预期先失败后通过。
- [ ] **Step 3: 提交** `test(kvmd): fake USB/IP FIDO server`

### Task 7: 代理进程（HID 后端）

**Files:**
- Create: `software/app/ipkvm/src/bin/kvmpanel-usbproxy/{main.rs,vhci.rs,pump.rs}`

**Interfaces:**
- Consumes: Task 1、2；Task 4 的目录约定。
- Produces（kvmd 依赖的命令行和 JSON 行协议，标准输出每行一个 JSON，标准输入每行一个 JSON）：
  - `kvmpanel-usbproxy list --server <host:port>` → 输出一行 `{"devices":[ExportedDevice…]}`，退出码 0；连接失败输出 `{"error":"connect"|"protocol"}` 退出码 1。
  - `kvmpanel-usbproxy run --server <host:port> --busid <id> --dir <PASSTHROUGH_DIR>`：
    1. 导入；设 `SO_KEEPALIVE`、`TCP_USER_TIMEOUT=10000`；两个 VHCI 根集线器的 `interface_authorized_default` 写 0；选空闲端口 attach；输出 `{"event":"attached","port":N}`。
    2. 等 sysfs 设备出现（≤ 5 s），读 `descriptors`，输出 `{"event":"device","vendor":…,"product":…,"speed":"full","interfaces":[{"number":1,"class":3,"subclass":0,"protocol":0,"backend":"hid"|"ffs"|null,"reason":…,"in":1,"out":1}]}`。
    3. 读一行 `{"select":[{"interface":1,"backend":"hid"}]}`；授权并认领这些接口（必要时卸下内核驱动），HID 接口读报告描述符，写 `$dir/hid.ptK/*`、`$dir/endpoints`；`ffs` 后端在 Task 11 之前输出 `{"event":"error","reason":"ffs_unavailable"}` 并退出 1；输出 `{"event":"prepared","in":a,"out":b,"hid":c}`。
    4. 等 `/sys/kernel/config/usb_gadget/kvmpanel/functions/hid.ptK/dev` 和 `/dev/hidgN`（≤ 10 s），开始搬运：hidg `read` 到的报告写中断 OUT（没有 OUT 端点时用 SET_REPORT 类请求）；中断 IN 以 100 ms 超时循环读，读到就写 hidg。输出 `{"event":"running"}`。
    5. 任何 libusb `NoDevice`/IO 错误、hidg 出错、标准输入关闭或收到 SIGTERM：输出 `{"event":"stopped","reason":…}`，detach 自己的 VHCI 端口，退出（错误退出码 1，正常 0）。
  - `kvmpanel-usbproxy detach --port <N>`：kvmd 恢复时清理残留端口。

- [ ] **Step 1: 写失败测试**（`vhci.rs` 内）：`free_port_picks_hs_hub_null_slot` 解析示例 `status` 文本（含 `hs`/`ss` 行、已占用行）返回第一个 `hs` 且 `sta=004` 的端口；`local_busid_for_port` 从 attach 后的 `status` 行取出 `local_busid`。
- [ ] **Step 2: 运行** `cargo test --bin kvmpanel-usbproxy`，预期失败。
- [ ] **Step 3: 实现 vhci 和 main 的协议流程、pump 的 HID 搬运。**
- [ ] **Step 4: 单元测试通过；ARM 交叉构建通过。** 端到端在 Task 10 验证。
- [ ] **Step 5: 提交** `feat(usbproxy): import, attach and relay HID interfaces`

### Task 8: kvmd 透传会话与接口

**Files:**
- Modify: `software/app/ipkvm/src/passthrough.rs`（会话、路由）、`src/lib.rs`（`Inner` 加 `passthrough: passthrough::Passthrough`，路由合并，启动时调用恢复）、`src/hardware.rs`（trait 加 `fn apply_usb_extra(&self, usb: &Value, media: &[(OsString, OsString)], extra: &[(OsString, OsString)]) -> io::Result<()>`，默认调用 `apply_usb` 忽略 `extra`）、`src/hardware/board.rs`（实现：把 `extra` 加进脚本环境；`apply_usb` 改为调用它并传空）、`src/config.rs`（`apply_usb_config` 在透传进行中返回 409 `passthrough_active`）、`src/usb_maintenance.rs`（开始维护前同样检查）
- Test: `software/app/ipkvm/tests/passthrough.rs`、`tests/common`（如需让测试服务器设置 `KVMD_USBPROXY`）

**Interfaces:**
- Consumes: Task 3 `budget::plan`；Task 7 的命令行和 JSON 协议；已有 `Storage::with_gadget_args`、`App::emit`。
- Produces:
  - 代理路径来自环境变量 `KVMD_USBPROXY`，默认 `/usr/sbin/kvmpanel-usbproxy`；`PASSTHROUGH_DIR` 固定为 `/run/kvmpanel-pt`，`--sim` 时为 `<data_dir>/pt`。
  - 会话快照文件 `<PASSTHROUGH_DIR>/session.json`：`{"pid":…, "port":…, "usb":<快照>}`。
  - HTTP（权限 `usb`）：
    - `GET /api/usb/passthrough` → `{"state":"idle|probing|ready|switching|active|restoring","server":…,"busid":…,"device":…,"plan":…,"error":…}`
    - `POST /api/usb/passthrough/devices {"server"}` → `{"devices":[…]}`；连接失败 502 `passthrough_unreachable`
    - `POST /api/usb/passthrough/probe {"server","busid"}` → 设备事件里的 `device`，状态 `ready`
    - `POST /api/usb/passthrough/connect {"interfaces":[n…],"dry_run":bool}` → `{"plan":{"released":[…],"in":…,"out":…}}`；`dry_run=false` 时执行切换，成功状态 `active`；预算不够 409 `endpoints_full` 带 `in_missing/out_missing/hid_missing`
    - `POST /api/usb/passthrough/disconnect` → 恢复，状态 `idle`
  - 每次状态变化 `emit("usb_passthrough")`；切换和恢复后 `emit("usb_reenumerated")`。
  - 后端选择：分类为 `Hid` 的接口在 HID 实例够用时走 `hid`，否则走 `ffs`。

切换顺序按设计 5.4：持 `cfg.apply` 锁 → 读 `applied` 为快照 → `plan` → 发 `select` → 等 `prepared` → `storage.with_gadget_args(plan.usb.storage, …)` 内调用 `hw.apply_usb_extra(plan.usb, media, [("PASSTHROUGH_DIR", dir)])` → 等 `running`（≤ 15 s）→ `active`。任一步失败：杀代理、`detach --port`、`hw.apply_usb(快照)`、删 `session.json`、状态 `idle` 并带 `error`。监视线程读到代理 `stopped` 或 EOF 时走同一恢复。

- [ ] **Step 1: 写失败测试**（`tests/passthrough.rs`，`--sim`，`KVMD_USBPROXY` 指向测试里生成的 sh 假代理，它按参数输出预设 JSON 行）
  - `fido_connect_releases_microphone_and_restores_on_disconnect`：probe → connect dry_run 返回 released `["microphone"]` → connect → 状态 `active`、`/api/usb/applied` 仍为原组合 → disconnect → `idle`。
  - `proxy_exit_during_switch_restores_snapshot`：假代理在 `prepared` 后退出 → connect 返回错误，状态 `idle`，`error` 非空，Sim 记录的最后一次 apply 为快照。
  - `apply_usb_is_refused_while_passthrough_is_active`：active 时 `POST /api/usb/apply` → 409 `passthrough_active`。
  - `startup_restores_leftover_passthrough`：预先写 `session.json` 后启动服务器 → 启动后 Sim 记录一次按快照的 apply，`session.json` 被删除。
  - `endpoints_full_reports_hid_missing`：假代理报告 5 个 HID 接口全选 → 409 且 `hid_missing ≥ 1`。
- [ ] **Step 2: 运行** `cargo test --test passthrough`，预期失败。
- [ ] **Step 3: 实现。** Sim 的 `apply_usb_extra` 在 `#[cfg(test)]` 或 `--sim` 下把调用记到可查询处（沿用 Sim 现有的 `gadget` 测试钩子方式）。
- [ ] **Step 4: `cargo test` 全部通过（已知 libturbojpeg WSL 失败除外）。**
- [ ] **Step 5: 提交** `feat(kvmd): transactional USB passthrough sessions`

### Task 9: 接口契约、Mock 和网页

**Files:**
- Modify: `software/app/api/openapi.yaml`（Task 8 的五个路径和错误码 `passthrough_active`、`passthrough_unreachable`）
- Create: `software/app/api/mock/src/routes/passthrough.ts`（假设备：一个 YubiKey，三个接口，按 Task 3 的规则返回 dry_run 计划，可连接和断开）；注册到 Mock 路由；`mock/test/passthrough.test.ts`
- Create: `software/app/web/src/settings/RemoteUsb.tsx` 及测试；Modify: `UsbFunctionsPage.tsx`（页面底部加该区）、中英文文案

网页行为：地址输入（默认 `127.0.0.1:3240`，提示 `ssh -R 3240:127.0.0.1:3240 <kvm>`）→「列出设备」→ 选设备「读取接口」→ 接口勾选列表（不支持的灰显并显示原因文案）→ 预览「将临时关闭：麦克风」和端点占用 →「连接」→ 顶部状态「远程设备已连接」和「断开」。收到 `usb_passthrough` 事件刷新状态。

- [ ] **Step 1: 写失败测试**：Mock 测试覆盖列出、probe、dry_run 计划、connect、active 时 apply 返回 409、disconnect；网页测试覆盖 YubiKey 只勾选 FIDO 后预览显示「麦克风」、点连接后显示断开按钮。
- [ ] **Step 2: 运行** `npm test`（mock 和 web 两处），预期失败。
- [ ] **Step 3: 实现。**
- [ ] **Step 4: 两处测试和 `npm run build` 通过；`cargo test --test mock_parity` 通过。**
- [ ] **Step 5: 提交** `feat(web): remote USB device passthrough`

### Task 10: QEMU 端到端与文档

**Files:**
- Create: `software/os/linux/qemu-passthrough-init.sh`、`qemu-passthrough-smoke.sh`（仿照 `qemu-gadget-*`）
- Modify: `docs/linux-6.18.md`（新增「USB/IP 透传」一节：接线方式、端点、限制、验证记录）、`docs/software-progress.md`、`HANDOFF.md`、`software/app/ipkvm/README.md`

来宾流程：启动假 FIDO 服务器 → `kvmpanel-usbproxy run --server 127.0.0.1:3240 --busid 1-1 --dir /run/kvmpanel-pt` → 读到 `device` 后写 `select` 接口 0 → `prepared` 后用 `MICROPHONE=0 PASSTHROUGH_DIR=/run/kvmpanel-pt kvmpanel-gadget start` → 在 dummy_hcd 主机侧找用途页 0xF1D0 的 hidraw，写 CTAPHID INIT，读回 nonce → 杀掉假服务器，断言代理输出 `stopped` 并退出 → `kvmpanel-gadget stop` 后用默认组合重启成功 → 打印 `PASS KVMPanel passthrough smoke`。

- [ ] **Step 1:** 写脚本；QEMU rootfs 带上 ARM 构建的 example 和代理。
- [ ] **Step 2:** 运行 `qemu-passthrough-smoke.sh zImage rootfs.cpio.gz`，输出 `PASS`。
- [ ] **Step 3:** 文档按「代码落地、构建、模拟、实板」分别记录；实板 YubiKey（usbipd-win 导出、经 KVM 接回同一台 PC，Windows 浏览器 WebAuthn 注册和登录、U2F）列为待测。
- [ ] **Step 4: 提交** `test(os): QEMU USB/IP passthrough smoke`

### Task 11: FunctionFS 通用接口后端

**Files:**
- Modify: `software/app/ipkvm/src/bin/kvmpanel-usbproxy/pump.rs`、`main.rs`；`examples/usbip_fake_fido.rs`（加一个 class 0xFF 批量回环接口，作为接口 1）；`qemu-passthrough-init.sh`

**Interfaces:**
- Consumes: Task 2 `ffs_descriptors`、`ffs_strings`；Task 4 的 `ffs.ptN/ready`。

行为：`ffs` 后端打开 `/run/kvmpanel-ffs/ptN/ep0` 写描述符和字符串，`touch ready`；处理 ep0 事件：`SETUP` 时把请求转发给远端（`wIndex` 换回远端接口号或端点地址），IN 方向把数据写回 ep0，OUT 方向先从 ep0 读数据再转发；`ENABLE` 后为每个端点开一个线程在 `epN` 文件和 libusb 批量/中断传输之间搬运；`DISABLE`、`UNBIND` 停止搬运。

- [ ] **Step 1:** 单元测试 `wIndex_maps_back_to_remote_interface`、`endpoint_file_order_matches_descriptors`。
- [ ] **Step 2:** QEMU 端到端加批量回环：主机侧对回环接口写 512 B 读回相同数据。
- [ ] **Step 3:** 单元、QEMU 通过后提交 `feat(usbproxy): FunctionFS backend for generic interfaces`，更新文档。
