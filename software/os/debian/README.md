# Debian 13 SD 镜像

KVMPanel 的 SD 系统采用 Debian 13（trixie）armhf 的 `minbase`。镜像预装 Vim、systemd、APT、网口和音视频诊断工具，并运行现有 `kvmd` 和 USB gadget。板级内核、设备树、STC8 及 T113 远端核固件仍按项目源码构建。 [Debian ARMv7](https://www.debian.org/releases/trixie/armhf/) · [板级驱动](../../../docs/linux-6.18.md)

## 从 SD 启动

1. 使用 `kvmpanel-debian13-armhf.img`，若拿到的是 `.img.xz` 就先解压。使用项目的 8 GB microSD，将镜像写入整张卡。写入会覆盖分区表和卡上数据。
2. 将卡插入 CARD1，接 USB2 串口看 UART0，参数为 1,500,000 8N1、无流控。默认启动项为 3.3 V 的 SD High Speed。UHS 是独立菜单项，先在实板验证 PF 电平、调谐及读写，再切换。
3. 第一次启动按串口提示设置 root 密码，然后用 `root` 登录。用 `vim --version`、`findmnt /data`、`ip -4 addr show eth0` 和 `systemctl status kvmd` 检查系统。网口默认通过 DHCP 获取地址，`kvmd` 按既有流程初始化账号。

新镜像为 3.5 GiB。MBR 后第 16 扇区存 SPL/U-Boot，2 MiB 和 2 MiB + 128 KiB 处各保留一份带 CRC 的启动环境。第一、第二分区是两个 1.5 GiB 的可启动系统，第三分区挂在 `/data`。首次启动将第三分区和 ext4 扩到卡尾。按标称 8 GB 计算，数据分区约 4.45 GiB，文件系统另有开销。旧单槽镜像迁移时先备份第二分区，重新写卡后恢复用户数据。 [U-Boot Allwinner 启动](https://docs.u-boot.org/en/latest/board/allwinner/sunxi.html)

### 升级包与回滚

网页可从 GitHub 检查版本或上传文件，Windows 托盘也可通过 Download/COMM 的 USB 2.0 High-Speed Bulk 上传同一包。应用包 `.tar` 包含完整的 `kvmd`、`panel` 与 `web/`，系统包 `.kvs` 包含压缩的完整根分区，内含配套的内核、设备树和基础应用。两个入口均计算 SHA-256。USB Bulk 另外逐块核对 CRC32，坏块重传。USB 更新时设备只枚举维护接口；以太网更新从收包到安装结束完全解绑普通 USB 功能。结束或失败后恢复先前的组合，挂着可写介质时先安全弹出。 [更新源和发布清单](../../app/api/README.md) · [USB Bulk 协议](usb-update.md)

系统更新写入空闲槽，刷出设备缓存并读回整个分区，验证与包内镜像的 SHA-256 相同后再保留本机登录凭据、登记一次试启动。点击重启后 U-Boot 先在冗余环境中消费试启动标记，再向新槽移交。新系统需能读写数据分区，并收到本机 KVM 服务的有效应答，才成为后续默认系统。试启动失败后，下一次复位返回原槽。账号和 ISO 等共享数据在第三分区，两代基础系统各自使用配套的应用目录。

普通系统包只带配套的 STC 版本号。只有需要分发 MCU 固件的发布才在构建时指定 `KVMPANEL_INCLUDE_STC=1`，额外放入 `/usr/share/kvmpanel/stc8.bin`。每次应用更新生效或新系统通过自检后，板端通过 UART2 读取 MCU 的实际版本。 [STC 版本检查](usb-update.md)

### SSH 登录

首次启动时通过 AUX-PWR / DBG 串口设置 Debian 的 root 密码。电脑与板子接入同一局域网后，用 `ssh root@<板子IP>` 登录，输入刚设置的系统密码。网页「设置 → 设备 → SSH」控制 Dropbear（TCP 22），默认开启。主机密钥保存在 `/data/kvmd/ssh`。要从板端连接其它主机，可直接运行预装的 OpenSSH 客户端 `ssh 用户名@地址`。

### AUX-PWR / DBG 串口速率

UART0 通过 CH343K 接电脑。SD 的 SPL、U-Boot、Linux 调试控制台使用 1.5 Mbaud。SPL 以 24 MHz 晶振驱动 APB1，已完成离线构建。上板时核对实际时钟及高速双向连续收发。115200 的恢复镜像走独立 FEL 配置。 [时钟与实测](../../../docs/linux-6.18.md#t113-i-时钟与-uart0) · [FEL 恢复](../u-boot/README.md#构建)

从原 4 Mbaud 版迁移时，先备份数据，再写入匹配的整卡镜像并更换 Windows 上位机。系统槽更新包只更新根分区，卡前部的 SPL/U-Boot 决定 DDR 训练和早期串口时钟。

### KVM 与断电

`systemctl status kvmd` 查看服务。其启动入口沿用应用升级和回滚逻辑。网页上的 DHCP、静态 IPv4 和 DNS 设置会更新 systemd-networkd 的 `20-eth0.network`。Debian 的 `gpiod` 2.x 可用于交互操作，`kvmd` 的服务路径优先查找私有的 1.x `gpioget` 和 `gpioset`，支持本项目既有的 GPIO 命令。SSH 和 mDNS 由 `kvmd` 根据保存的设置开关。 [networkctl](https://manpages.debian.org/trixie/systemd/networkctl.1.en.html)

正常关机执行 `systemctl --check-inhibitors=yes poweroff`。systemd 停止服务并清理存储后，STC8 helper 检查可写挂载和 swap，再请求 STC8 进入待断电状态，最后由内核经 UART2 发断电帧。重启不走这个路径。在线升级沿用 `--hold-wired` 并持有 systemd 的关机阻止锁，使用条件见 [STC8 说明](../../firmware/stc8/README.md#在线升级)。 `kvmpanel-stc-heartbeat.service` 每 1 s 向 STC 发系统心跳。超过 10 s 未收到时，STC 断电重启整板；服务停止时会先解除。STC 停止应答时，服务拉高 UPDATE_HOLD，直到 STC 重新接管。详见 [系统心跳](../../firmware/stc8/README.md#系统心跳与互相重启)。 [systemd-shutdown](https://www.freedesktop.org/software/systemd/man/latest/systemd-shutdown.html)

遇到 SD 启动问题，可按 [FEL 恢复](../u-boot/README.md#加载到内存)先验证 DDR 和内核。若 U-Boot 和 Linux 已可通过 FEL 运行，可加载默认 High Speed DTB，指定 `root=PARTUUID=<卡上第一分区的 PARTUUID> rootwait ro` 来验证 Debian 根分区。

## 构建

在 Linux 或 Ubuntu WSL 构建。需要 `mmdebstrap`、`sfdisk`、`e2fsprogs`、`dtc`、`mkenvimage` 和 Debian 13 归档密钥。打系统升级包使用构建机已有的 Python 3；随包分发 STC 二进制时还需 SDCC 和 makebin。x86 主机需要能通过 binfmt 和 QEMU 执行 armhf，先用 `arch-test armhf` 确认。Ubuntu 如果只有旧版 Debian keyring，可将 Debian 官方的 `debian-archive-keyring` 软件包解包后，将其中的 `usr/share/keyrings/debian-archive-keyring.gpg` 路径传给 `bootstrap.sh`。 [Debian 归档密钥](https://ftp-master.debian.org/keys.html) · [密钥软件包](https://packages.debian.org/trixie/debian-archive-keyring)

先按 [内核及组合 DTB](../../../docs/development.md#构建应用所需的内核模块和组合-dtb) 构建 `zImage` 和 `sun8i-t113i-kvmpanel-drivers.dtb`。构建 SD 用的 U-Boot 时使用已有的 FEL 配置并选择 SD 设备树。

```bash
set -e
project=/mnt/d/MyProj/KVMPanel
work="$HOME/work/KVMPanel"
ubsrc="$work/upstream/u-boot"
ubout="$work/build/u-boot-kvmpanel-sd"
stage="$ubsrc/dts/upstream/src/arm/allwinner"

for patch in "$project/software/os/u-boot/patches/"*.patch; do
    git -C "$ubsrc" apply --reverse --check "$patch" 2>/dev/null ||
        git -C "$ubsrc" apply "$patch"
done
for file in sun8i-t113i-kvmpanel.dts kvmpanel-stc-power.dtsi; do
    source="$project/software/os/linux/dts/$file"
    test -e "$stage/$file" || ln -s "$source" "$stage/$file"
    cmp "$source" "$stage/$file"
done
file=sun8i-t113i-kvmpanel-sd.dts
source="$project/software/os/u-boot/$file"
test -e "$stage/$file" || ln -s "$source" "$stage/$file"
cmp "$source" "$stage/$file"
mkdir -p "$ubout"
"$ubsrc/scripts/kconfig/merge_config.sh" -m -O "$ubout" \
    "$project/software/os/u-boot/configs/kvmpanel_fel_defconfig" \
    "$project/software/os/u-boot/configs/kvmpanel_sd_ab.fragment"
"$ubsrc/scripts/config" --file "$ubout/.config" --set-str DEFAULT_DEVICE_TREE allwinner/sun8i-t113i-kvmpanel-sd
make -C "$ubsrc" O="$ubout" CROSS_COMPILE=arm-linux-gnueabihf- olddefconfig
make -C "$ubsrc" O="$ubout" CROSS_COMPILE=arm-linux-gnueabihf- -j"$(nproc)"
make -C "$ubsrc" O="$ubout" CROSS_COMPILE=arm-linux-gnueabihf- u-boot-initial-env
```

用 [现有应用交叉构建](../../../docs/development.md#构建-kvmd-与验证镜像) 准备 Buildroot 的 `target/` 目录，使用当前代码重新构建 `kvmd`、`kvmpanel-system-update` 和 `kvmpanel-stc-power`。这里只取静态应用和 USB 脚本。若启用了 `BR2_PACKAGE_KVMPANEL_AMP`，也会带上 C906 和 HiFi4 的回环固件及调试程序。固件若由另一份 Buildroot 构建提供，可通过 `BUILDROOT_AMP_TARGET` 指定其 `target/`。网页按 [网页构建说明](../../app/web/README.md) 生成 `dist/`。下例可将 `kout` 和 `bout` 改为已有构建目录。使用 WSL 时，把输出目录放在 Linux 文件系统，以保留根文件系统的所有权和权限。

```bash
kout="$work/build/linux-plan2"
bout="$work/build/buildroot-plan2"
out="$work/build/debian-kvmpanel"
mkdir -p "$out"
sudo sh "$project/software/os/debian/bootstrap.sh" "$out/base-armhf.tar"
sudo bash "$project/software/os/debian/build-image.sh" "$out/base-armhf.tar" \
    "$ubout/u-boot-sunxi-with-spl.bin" "$kout" "$bout/target" \
    "$project/software/app/web/dist" "$out/kvmpanel-debian13-armhf.img"
```

设置 `KVMPANEL_SYSTEM_BUNDLE="$out/system.kvs"` 可同时生成整槽更新包。使用 `KVMPANEL_SYSTEM_VERSION` 指定系统的 SemVer 版本（默认取 kvmd 的 Cargo 版本）。Buildroot 的 FEL 诊断镜像另行按原流程构建。

带 USB 麦克风支持的镜像使用新版 bootstrap 安装 aplay、arecord，并从启用了 BR2_PACKAGE_KVMPANEL_AMP 的 Buildroot 目标复制本版 HiFi4 固件。 [音频接入与验证](../../../docs/linux-6.18.md#麦克风与-usb-音频)

构建带副屏的镜像时，按 [Dashboard 构建说明](../../app/dashboard/README.md#构建与启动) 生成 ARM 静态二进制，将 `KVMPANEL_DASHBOARD_BINARY` 传给 `build-image.sh`。脚本安装并启用 `kvmpanel-dashboard.service`，存在 `/dev/fb0` 时随系统启动。触摸设备确认后，可在 `/etc/default/kvmpanel-dashboard` 设置 `KVMPANEL_TOUCH`。

## 离线验证

2026-11-25 在 QEMU Cortex-A7 的 8,000,000,000 字节虚拟 SD 上验证了分区扩容、SSH、共享数据和应用目录。错误的网络包摘要返回 422，备用槽保持原内容。有效包写入备用槽后通过全分区读回。模拟 U-Boot 消费一次试启动标记，分别核对新槽确认、旧槽回退、root 密码、SSH 主机密钥与用户数据。新槽试启动期间 USB0 保持解绑，确认完成后恢复正常配置。

虚拟 USB 主机通过控制传输读到了高速维护接口、两个 512 字节端点和 WinUSB 描述符。另验证了可写虚拟盘阻止升级、网络上传中途断开、校验失败和应用试运行成功后的 USB 恢复。该组测试关闭了麦克风，模拟控制器缺少音频等时传输支持。实板待测 Windows 驱动绑定、含双麦克风的 USB 恢复、实际升级用时、U-Boot 引导与看门狗复位。

模拟 USB 主机还通过 HID 登录、切换到 Bulk，分别传输了完整的应用与系统包，核对了 CRC 错误重传和安装结果。 [测试包大小和传输用时](usb-update.md#离线验证)

2026-11-23 构建了板用 U-Boot、内核和 Debian SD 镜像，检查了分区、两个 ext4 文件系统、SPL 偏移和两份启动 DTB。在 512 MiB 的 QEMU Cortex-A7 客体用快照验证了首次密码设置、Vim 9.1、数据分区挂载、DHCP、网页与 `/api/health`、USB gadget 配置，以及通过 KVM API 改静态地址和 DNS。虚拟串口测试证明可写根分区时只发取消命令，systemd 清理存储后依次发送准备和待断电命令。关机阻止锁也通过测试。SD 冷启动、最后的 UART2 断电帧和实板外设请见 [当前交接](../../../HANDOFF.md)。

### QEMU 内存占用

2026-11-23 测量同一份 Debian 13 SD 镜像。QEMU 配置为双核 Cortex-A7、512 MiB RAM 和 32 MiB CMA，Linux 6.18.64 报告 `MemTotal` 为 492.2 MiB。进入用户态后每 200 ms 采样，系统占用按 `MemTotal - MemAvailable` 计算。启动窗口截止到串口登录且 `kvmd` 已启动约 3 秒后。

| 阶段 | 系统占用峰值 |
|---|---:|
| 首次启动，含 root 密码设置 | 63.0 MiB |
| 第二次启动 | 108.6 MiB |
| 第二次启动后空闲 30 秒 | 76.5 MiB |

空闲 30 秒占用 69.6～76.5 MiB，平均 70.7 MiB，窗口结束时可用 422.6 MiB。`kvmd` 首次与第二次启动的采样时点峰值 RSS（`VmHWM`）分别为 6.7 和 36.2 MiB，空闲窗口结束时的 PSS 为 36.2 MiB。采样进程的 RSS 约 0.4 MiB，计入系统占用。测量时 Vim 未启动，无活跃 KVM 会话。实板 HDMI 采集、编码、显示和 DMA 缓冲的峰值待测。

旧版用户态已用相同测试内核、采样方式和已有 `/data` 复测。 [Buildroot 内存对照](../buildroot/README.md#qemu-内存占用)
