# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## Dashboard 本地 LLM 卡片

核对日期 2026-12-08。

- 链路：`software/app/pc-telemetry/local_llm.c`（WinHTTP 每秒读 Basalt `/health`、`/metrics`，`local_llm_build` 是纯函数）→ `companion_cards.c` 每次发布带 `data.llm` → kvmd `src/companion/cards.rs`（6 秒超时，schema `Companion.llm`）→ 副屏 `companion_view.c` 的 AI 页（横屏两栏）。按钮：副屏 `llm_control`（start/load）→ kvmd `queue_llm` → `dashboard.publish` 回复 `llm_action` → 上位机 `local_llm_action`（start 跑 `KVMPANEL_LLM_START`，load 发 `POST /v1/load`）→ `llm_ack`。Mock 初始离线，点启动后变 generating。
- 状态：`offline`（/health 不通，约 2 秒判定）、`unloaded`、`loading`（`load_percent`）、`asleep`、模型在线时取 Basalt 的 `live.state`（`idle`/`reading`/`generating`，未知值记作 `idle`）。速度算法照 Basalt 网页：解码实时或上次请求，预填实时或上次新读 ≥512 token 的请求。
- 已验证：`pc-telemetry	est.cmd`（含 `local_llm_test.exe`）、`build.cmd`；`local_llm_test.exe --live` 本机实测 generating，`KVMPANEL_LLM_URL=http://127.0.0.1:1` 得 offline；WSL kvmd 全量（仅既有 `mcp::image` 失败）；Mock 84 项；副屏原生、ARM 构建和无屏启动；截图夹具在 `build/dashboard-shot`（不提交）。
- 本机要让启动按钮出现，需给上位机设用户环境变量 `KVMPANEL_LLM_START`（例如 `pwsh -NoProfile -File G:asalt-engineasalt-ctl.ps1 start`）后重启上位机。
- 注意：旧版 kvmd 收到 `llm` 会拒收整份卡片，上位机和板端要一起更新。显式设成 `lv_font_montserrat_16/28` 的标签没有回退字体，缺 `·`、`—` 字形，所以新卡片只用 ASCII。截图夹具照 `main.c` 设好字体回退链后确认：配额行、日期等现有文字里的 `·` 也显示方框（思源黑体 CJK 子集里没有），是既有问题，待处理。
- 剩余：实板 USB 联调；真实 Basalt 上点启动和加载；Basalt 真实 unloaded/loading/asleep 时的返回只用夹具对过，卸载模型时用 `local_llm_test.exe --live` 核对。
- 接手入口：[上位机卡片](software/app/pc-telemetry/README.md#usb-dashboard-卡片)、[协议](software/app/api/host-agent.md)。

## USB/IP 远程设备透传

核对日期 2026-12-07。

- 按 [实施计划](docs/superpowers/plans/2026-12-07-usb-passthrough.md) 分 11 个任务推进，设计见 [usb-passthrough-design](docs/superpowers/specs/2026-12-07-usb-passthrough-design.md)。
- 已合入 `main`（WSL 单元和集成测试通过，未上 QEMU 和实板）：
  - Task 1 `src/usbip.rs`、Task 2 `src/usbdesc.rs`、Task 3 `src/passthrough/budget.rs`
  - Task 4 gadget 脚本的 `PASSTHROUGH_DIR`、Task 5 内核 `USBIP_VHCI_HCD` 和 `kvmpanel-usbproxy` 打包（rusb vendored 静态链接）
  - 代理的 `vhci.rs`（选口、授权）；Task 8 `src/passthrough.rs`（事务式会话、`/api/usb/passthrough`、kvmd 重启后从 `session.json` 恢复）
- 进行中（Codex 负责人派 Qwen，Orca 运行 `run_2484c72619be`）：Task 6 `.worktrees/pt-fakefido`、Task 7 `.worktrees/pt-proxy`、Task 9 `.worktrees/pt-web`。主代理写 Task 11 FunctionFS 后端，工作树 `.worktrees/pt-ffs`。
- 已知限制（Task 11 处理）：多个备用设置复用同一端点地址时 FunctionFS 绑定返回 EINVAL；非零控制端点要拦截；除 HID 0x21 外的类描述符不进 FunctionFS 描述符。
- WSL 全量测试：`mcp::image::tests::passthrough_crop_scale_and_luma` 缺 libturbojpeg 必败；测试偶发超时的原因是 WSL 的 `HTTP_PROXY` 把发往 127.0.0.1 的请求转给了本机代理（reqwest 不认 `NO_PROXY` 里的 `127.*`），f818edc 已让测试客户端不走代理。
- 接手入口：Task 6、7、9 的负责人报告「通过」后在对应工作树跑验收命令再提交；全部合入后做 Task 10 QEMU 端到端，再上 YubiKey 实板。

## MCP OCR 资源对比

核对日期 2026-12-07。

- 脚本和结果在 `software/ocr-bench/`（66ae0f6；HiFi4 测速 `fc32933`），用法和数据见 [对比说明](software/ocr-bench/README.md)。模型用 `fetch.sh models` 下载到 WSL `~/work/KVMPanel/upstream/ppocrv6`，环境用 `fetch.sh venv`（uv，WSL 没有 python3-venv）。
- 已验证（WSL，ONNX Runtime 单线程）：关内存池、检测长边 960 时峰值 tiny 229 MB、tiny → small 级联 279 MB、tiny 检测 + small 识别 287 MB、small 318 MB、medium 513 MB（含约 63 MB 的 Python 和运行时）；medium 比 tiny 慢 20 倍以上。准确率（`score.py`，字符 3 元组 F1）：tiny 95.3、级联 95.8、tiny 检测 + small 识别 97.3、small 97.7、medium 97.2。内存主要花在检测激活上，开内存池或用原始分辨率会翻倍。
- HiFi4 int8 单层实测（`layers.py` 列层并与 `count.py` 总数一致，`hifi4/xcc-ocr.sh build`、`run ideal`、`run ddr 60`，`hifi4/estimate.py` 外推）：nnlib `sym8sxasym8s` 内核在 tiny 检测上约 2.4 乘加/周期（理想）、1.3（DDR-60），一整屏约 6 s 到 11 s，比旧的 4 乘加/周期粗估慢约一倍；没算激活等非乘加算子，也没真的量化模型。
- 结论：选定 tiny 检测 + small 识别（检测长边 960，不开内存池）。按置信度的级联几乎不提高准确率，不用。HiFi4 上 tiny 一整屏约 10 s 量级，small 识别再慢约 6 倍，OCR 留在 A7。
- 下一步：在 T113 上选 armhf 推理框架实测，再另起 MCP `screen_text` 设计；不需要实板的是改进级联触发条件。两项都在 [软件进度 TODO](docs/software-progress.md#todo)。

## GTCRN 降噪移植与阵列库接入

核对日期 2026-12-07。

- 代码在 `software/firmware/gtcrn/`（`export.py` 导出权重和参考向量，`gtcrn.c`/`gtcrn.h` 纯 C 推理，`gtcrn_dns3.c` 生成的权重，`gtcrn_test.c` 对照测试）和 `software/firmware/micarray/src/neural.c`（编译开关 `MICARRAY_GTCRN`，默认关）。用法和数据见 [GTCRN 说明](software/firmware/gtcrn/README.md)。torch 环境在 WSL `~/work/KVMPanel/build/gtcrn-venv`，上游仓库 `~/work/KVMPanel/upstream/gtcrn`（502ebfa）。
- 已验证（不含实板）：主机 611 帧与 PyTorch 流式模型输出 SNR 133.9 dB；模拟器 611 帧 134.3 dB，每帧 1.10M 周期（68.9 MHz，理想）、1.255M（78.4 MHz，DDR-60）；阵列库开关打开时 `make neural` 的 `test_postfilter` 8 项通过，降噪量相同时语音 SDR 比 Wiener 高约 8 dB（合成场景）；阵列库加 GTCRN 约 120 MHz（DDR-60，Wiener 约 39 MHz）；`make -C software/firmware/t113-amp XCC=1 GTCRN=1` 可链接，`.text` 52 KB、`dsp_data` 用约 450 KB。默认构建不变，阵列库主机测试 17 项和 t113-amp 主机测试通过。
- 没做：固件 `GTCRN=1` 在模拟器里的启动和收发、运行时开关（要改 `KVC1`、`kvmd`、上位机）、真实噪声下的增益和强度标定。
- 接手入口：实板录到显卡噪声后按 [软件进度 TODO](docs/software-progress.md#todo) 的「GTCRN 实板评估」对比 Wiener 和 GTCRN。

## HiFi4 本地 SRAM 探针

核对日期 2026-12-07。

- 独立固件、板上脚本和解码器在 `software/firmware/hifi4-sramtest/`（`1d66889`），用法见 [探针说明](software/firmware/hifi4-sramtest/README.md)。用于确认 DRAM0/DRAM1 的实际大小：数据手册 V1.4 写 D-RAM 共 64 KB，核心配置 `aw_axi_cfg0` 的 core-isa.h 写每块 128 KB。
- 已验证（不含实板）：GCC 构建，代码只占 IRAM 0x400000–0x400c8c，资源表在 0x4fc00000，数据和栈在 0x4fc01000–0x4fc01990，DRAM0/DRAM1 内没有任何段；ISS 正常运行 3165 次访问到 DONE，故障变体的非对齐访问记 EXCCAUSE 9 后继续，KVEX 变体 `ill` 进停机记录，只跳过 0x00428000 时扫描孪生点和 +32 KiB 别名对一并跳过；`decode_test.py` 的完整、32K 镜像、32K 后异常、32K 后读 0 四种模型结论正确；shellcheck 通过。ISS 所有地址都有存储，越界和镜像只能在实板上看到。
- 手动复位依据：RST_DSP 为 CCU 0x02001c7c bit16，低有效（ccu-sun20i-d1.c:1306）；runstall 为 DSP_CTRL0 0x01700004 bit0（sunxi_hifi4_rproc.c）。
- 接手入口：板上把 ELF、`sram-test.sh`、`decode.py` 放同一目录，`sudo ./sram-test.sh`；卡死时按提示 `--skip-above <地址>` 重跑。结果写进 [软件进度 TODO](docs/software-progress.md#todo) 的「HiFi4 本地内存与实板负载」，再据此决定 HiFi4 的数据放 DRAM 还是 DDR。
