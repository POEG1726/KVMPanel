# hifi4-sramtest — HiFi4 本地 SRAM 容量探针

T113-i 上 HiFi4 核对 DRAM0/DRAM1(0x00420000 / 0x00440000)到底有多大:
手册说 D-RAM 共 64 KiB,核配置(aw_axi_cfg0 的 core-isa.h)却声明每块
128 KiB。本固件在 DSP 上直接读写这两个区间,检测存在性、别名(mirror)
和卡死位,结果写到 DDR 非缓存视图 0x4FC02000,Linux 用 devmem 读取。
所有结果字段的权威定义在 `sramtest.c` 文件头的布局注释里。

## 文件

| 文件 | 说明 |
| --- | --- |
| `start.S` | 向量表、核初始化、异常处理(探针异常记录后继续,其余 KVEX 停机) |
| `probe.S` | 两条带标签的探针访存指令(异常处理器据此恢复) |
| `sramtest.c` | 探测流程 A/B/C/D 和结果区布局 |
| `link.ld.S` | 代码放 IRAM 0x00400000-0x00403FFF;数据/栈/结果全在 0x4FC00000 起 |
| `Makefile` | `make O=.. XTENSA_CROSS_COMPILE=xtensa-hifi4-elf- [SIM_FAULT=1\|SIM_KVEX=1]` |
| `sram-test.sh` | 板上运行脚本(经 remoteproc 加载、devmem 轮询解码、退出前恢复 echo 固件名) |
| `decode.py` | 把 "地址 值" 文本转储解成表格(ISS 和板上脚本共用格式) |
| `decode_test.py` | 用内存模型检查 decode.py 的每 bank 结论 |

## 构建

需要 GCC 交叉工具链(`~/work/KVMPanel/upstream/xtensa-hifi4-cross/bin`)。

```sh
make O=build XTENSA_CROSS_COMPILE=xtensa-hifi4-elf-
```

产物 `build/hifi4-sramtest.elf`:代码段 0x400000 起(<0x404000),
`.resource_table` 在 0x4FC00000,其余数据/栈在 0x4FC01000-0x4FC01990;
任何段都不落在 0x00420000-0x0045FFFF,测的就是裸 DRAM0/DRAM1。

## 板上运行

```sh
sudo ./sram-test.sh                    # 全量探测
sudo ./sram-test.sh --skip-addr 0x00420000,0x00440000
sudo ./sram-test.sh --skip 1,8         # 跳过探测点(编号见 sramtest.c)
```

脚本要求 root + devmem(板上内核 `CONFIG_DEVMEM=y`、`STRICT_DEVMEM` 未开)。
sunxi HiFi4 remoteproc 驱动是"加载即启动",所以脚本在 `echo start > state`
之前用 devmem 写跳过块(SRTP,0x4FC01F00,不跳过时清掉 magic,免得沿用上次
的列表),并清掉结果头,固件没起来时不会把上次的结果当成这次的。

卡死处理(独立复位):心跳 2 秒不动或超时,脚本打印卡住的地址和操作,
`echo stop > state`(驱动置 runstall 并拉低 RST_DSP),再给出重跑命令:

```sh
sudo ./sram-test.sh --skip-above 0x00428000   # 跳过该 bank 内此地址及以上全部探测点
```

某地址不存在,更高地址一般也不存在,所以按 bank 截断,一次重跑就够;两个
bank 都卡时给两次 `--skip-above`。主列表点和扫描点地址重合时固件会一并跳过,
阶段 C 的别名对只要基址或目标被跳过/出过异常就不执行。remoteproc 停不下来时,
脚本打印手动停核方法:DSP_CTRL0 0x01700004 bit0 置 1(runstall),
CCU 0x02001C7C bit16 清 0(RST_DSP 低有效,ccu-sun20i-d1.c:1306);再不行就断电。

运行结束脚本停掉 DSP,固件名恢复为 kvmpanel/hifi4-echo.elf。

## 读结果

`decode.py` 输出主列表、1 KiB 扫描、别名对、异常记录,最后每个 bank 一行结论。
结论按扫描读回值反推"这是写给哪个地址的图案"(图案 = (地址 ^ 0x5A5AA5A5) + seed),
不同来源的个数就是 1 KiB 网格上真实存在的单元数:

- `all 128 KiB distinct`:整块都在,无镜像;
- `N distinct 1 KiB cells ... mirrored, period 0x8000`:实际 N KiB,高地址镜像回低地址;
- `... fault from 0x...`:越界访问报异常(EXCCAUSE 见主列表);
- `... read junk from 0x...`:越界读到 0 或固定值、写入无效。

主列表 `alias_of X` 表示该地址读到的是写给 X 的值,即两者是同一单元。

## 仿真(ISS)

```sh
~/opt/xtensa-ri-2020.4/.../XtensaTools/bin/xt-run --noreset --cmdloop build/hifi4-sramtest.elf
```

cmdloop 里用 `break <sramtest_spin>`、`continue`、`info mem -p 0x4fc02000[0x440]`,
输出直接喂 `decode.py`。仿真只是链路验证,容量结论以实板为准:

- ISS 把所有非本地地址按需当作 PIF 存储回,0x00500000、0x60000000 这类
  "不存在"的地址不会报错,也不会有别名——所以 SIM 版额外加点里只有非对齐
  0x00420001 触发 EXCCAUSE 9。
- `SIM_FAULT=1` 变体验证"探针异常记录后继续";`SIM_KVEX=1` 变体在 DONE 之后
  执行 `ill`(EXCCAUSE 0),验证 KVEX 停机路径(不要用 BREAK,它会进片上调试)。
- ISS 里 DDR 未写过的字不是 0,仿真写跳过块时 9 个字都要写(板上脚本也是全写)。
- 解码结论的镜像/越界判断在 ISS 上无法触发,由 `python3 decode_test.py` 覆盖:
  按固件 A/B 阶段顺序回放 128K 完整、32K 镜像、32K 后异常、32K 后读 0 四种内存。
- xt-gdb `target sim` 在该安装里不可用;`--exit_location` 会破坏 `--noreset`。
