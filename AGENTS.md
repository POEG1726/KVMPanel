# 项目约定

这是个人兴趣项目，优先简单、能用，按实际需要再拆模块。

- 主功能：IP KVM 和 PC 机箱 Dashboard 副屏。
- 先看 README；不要提前建立商业发布、合规、验收等流程。
- 不建立 tools 目录，不额外维护文件哈希和提交指纹清单。源码记版本、来源和位置即可。
- 保留已有改动；上游大源码放 sources 和 WSL，自己的代码、配置和补丁放主仓库。
- 需要隔离的工作树时，建在项目内的 `.worktrees/<名称>`，该目录已被 Git 忽略。不要在 `D:\MyProj` 下创建同级目录。临时脚本和检查输出放 `build/` 或 WSL。
- 提交的作者和提交者一律用仓库配置的身份（POEG1726）。不要用 `--author`、`-c user.*` 或 `GIT_AUTHOR_*` 等环境变量改成 Codex、Claude 等 AI 身份，提交信息也不加 AI 共同作者行。本地 Git 钩子会拒绝这类提交，不要用 `--no-verify` 绕过。WSL 里提交报身份未知时，先告诉用户，不要自己设置身份。
- 按改动做必要验证，技术结论记在对应的开发说明里。
- 按能独立验证和交付的小功能分批提交到本地 Git。同一任务含多个独立功能时，分别在各功能通过必要验证后提交，例如 USB 配置、Windows 上位机和 Dashboard 可各自成批。每批一起提交该功能的代码、必要测试和相关文档。单行调整、文案和中间修正随所属功能提交，除非用户明确指定单独提交。
- 需要 Windows shell 时用 PowerShell 7（`pwsh`），不用 Windows PowerShell 5.1（`powershell.exe`）。`.cmd`/`.bat` 脚本也从 `pwsh` 调用。
- 每次在本仓库成功创建 Git 提交后，立即在当前会话通知用户，注明分支、短提交 ID 和改动概要。同一会话里有多次提交时，每次都要通知。
- 烧录、供电、复位等硬件操作按当前任务的授权范围执行。

## 软件进度与交接

- 开始软件任务前，读 [软件进度](docs/software-progress.md) 和 [当前交接](HANDOFF.md)。用当前源码、`git status`、相关工作树和验证记录核对要接手的事项。旧计划的临时交接只供查阅历史。
- 开始实际处理一项工作时，把该项移到软件进度的 **In Progress**。验证后将完成的部分移到 **已完成**，注明验证范围。尚未完成的部分留在 **In Progress**，或移回 **TODO** 并写明前置条件。
- 发现失效的路径、状态或接手动作时，当次改正或删除。无法复核的结论标为待确认，并写明核对方法。
- 每次结束、暂停或移交软件任务前，更新软件进度并核对交接。`HANDOFF.md` 按最近一次实际进展从新到旧排列，最多保留五项软件工作，最新一项计入五项。新工作有进展就在顶部添加一项，继续已有工作就更新原条目并移到顶部，超出五项时删掉最旧的一项。
- 每项交接写明当前状态、已验证的范围、剩余事项和接手入口。重新核对内容后才改核对日期，仅复核或维护交接文档时沿用原排序。
- 如改动影响已有验证，注明适用版本和待复测项。分别记录代码落地、构建、模拟和实板结果。

## Splitting work across agents in Orca

Applies when you are the main agent (not a dispatched worker) running inside Orca (`ORCA_CLI_COMMAND` is set). Dispatched workers follow their spec, not this section.

### Budget and agents

- Claude: $100/month subscription, the most headroom. Codex: $20/month, the tightest. Local Qwen: effectively free. Give Qwen whatever it can do; use Codex only where listed below; Claude does the rest.
- Qwen: `--agent opencode` runs Qwen3.8-Flash-Next on the local Basalt box (NVFP4, config in `~/.config/opencode/opencode.json`, Basalt config in `G:\basalt-engine\basalt_config.json`). Models: `basalt/qwen38fn-noproj` (the default, speed projection off) and `basalt/qwen38fn-proj` (speed projection on). Session titles use `qwen38fn-noproj` with variant `none` (no thinking) through `agent.title`; there is no separate no-thinking model. Basalt parks a conversation that loses its slot (at least 8,192 tokens) in RAM (8 GiB) and on disk (64 GiB, also kept across restarts), and restores it when that conversation's next request arrives, instead of re-reading the whole prompt. It scores 28 on the Artificial Analysis Intelligence Index v5.0.2 versus about 62–65 for cloud frontier models (checked 2026-12-07); ignore vendor SWE-bench claims, and the local quantized build may be weaker still. It is fast (about 8 s from task to report in the connectivity test; AA's "25 min per task" is for Alibaba Cloud's API, not this box) and costs nothing. The server handles 4 parallel requests: at most 4 Qwen workers at once on this machine, counting those started by Codex leads and by other main agents (see Dispatching).
- Codex: `--agent codex`, ChatGPT `gpt-6.2-sol` at high effort (the default in `~/.codex/config.toml`; pass `--model`/`--effort` explicitly if that config changes).
- Claude: the main agent itself, or an Orca `claude` worker when a large Claude-owned piece can run in parallel with the main agent's own work.

### Who does what

Decide per task, in this order:

1. Hardware judgement or action (circuits, flashing, power, reset), final review, commits, trade-off decisions: main agent only.
2. Interfaces and behaviour already pinned down, so the work is mostly writing code to a spec: Qwen. Examples: Dashboard pages and components, Windows host app UI and logic, config parsing, scripts and small tools; writing or extending tests; fixing bugs with a known cause; refactors with explicit instructions; running builds or tests and reporting output faithfully; searching code, summarising logs or docs; renames, bulk replacements, comments, formatting. When unsure, try Qwen first; it is fast and free. A pinned-down external interface (CLI, wire format, API) does not make the implementation pinned down: a large task whose internals still need protocol, kernel or timing judgement does not go to Qwen.
3. Complex but small (a few files, a bounded change, but needs judgement Qwen lacks): Codex writes it directly.
4. Everything else complex: Claude. This covers large complex coding, architecture and design, cross-module debugging, bugs of unknown cause, signal-processing algorithm design and tuning (e.g. micarray MVDR, post-filter), and hard driver or USB protocol details.

Escalation: if Qwen's result is still wrong after its review rounds, move the task up to Codex (small) or Claude (large) rather than retrying Qwen indefinitely.

### The main agent works too

- Never dispatch and then just wait for reports. Right after dispatching, start the main agent's own share: Claude-owned coding, merging and verifying finished work, integration and end-to-end tests, docs, progress and handoff updates.
- Wait only when nothing left is independent of pending reports. Orca wakes you on `worker_done`; do not poll, except for the Qwen stall checks in "Keeping Qwen from stalling".
- Do not duplicate work a worker is doing. Before starting something yourself, check it is not already dispatched.

### Dispatching

- One task per worktree in `.worktrees/<name>`, branched from current `main`. A Codex lead and the Qwen worker it starts share their task's worktree; independent tasks never share one. If `main` changes an interface the task depends on before it finishes, tell the worker or recreate the worktree rather than merging stale code.
- Workers never commit. The main agent verifies, commits on the task branch, then cherry-picks or merges into `main`.
- The 4 Qwen slots belong to the Basalt server, not to one main agent: other main agents working in this repo at the same time, and Orca Runs from other projects, draw on the same 4. Each main agent counts one slot for every Qwen worker it starts and one for every Codex lead that will start Qwen, and releases it when that Qwen worker or Codex lead finishes or terminates.
  - Split the slots when another main agent is active in this repo (it shows up in `ListAgents`, or its worktrees or uncommitted work are present): agree a split by message, 2 each unless agreed otherwise. Until it answers, use at most 2. Tell it when you hand over or take back slots.
  - Before every start, check the machine-wide count: list Runs with `orca orchestration run-list --environment local`, then for each Run `orca orchestration worker-list --environment local --run <id> --terminal-state active`, counting rows with `agent=opencode` and `liveness=live`. Add your own Codex leads that have not started their Qwen yet. Do not start a Qwen worker, or a Codex lead that will start one, if that total would exceed 4 or your share; wait for a slot instead.
- Specs are self-contained: the run rules from "Keeping Qwen from stalling" (for Qwen), goal and expected behaviour, relevant interfaces and files with exact signatures, what may and may not be changed, and the acceptance commands (build, test, lint) with the known-failing tests named. Ask for a `worker_done` report listing changed files, test results lines, and any deviation from the spec.
- Split by independent acceptance criteria, not by file count. Batch closely related changes that share files, context or tests (e.g. a set of related Dashboard UI edits is one Qwen task). Do not dispatch trivial changes when the coordination overhead outweighs the savings in cloud-model usage or time; Qwen work saves Claude quota even when it is not faster.
- Workers must not weaken tests, suppress errors or change acceptance criteria to make a task pass.
- Before restarting Basalt, changing its config or renaming the models in `~/.config/opencode/opencode.json`, make sure no Qwen worker is running anywhere on this machine (the machine-wide count above is 0) and `GET http://127.0.0.1:8080/v1/status` shows `activity.in_flight` 0. Tell the other main agents first and wait until their Qwen workers have finished.

### Keeping Qwen from stalling

Qwen has stalled several times: it ended its turn while a background job ran and then sat idle, ran tests that hung without a timeout, and reran a self-made mutation test loop for over an hour, leaving hung test processes behind. Orca wakes a supervisor only on `worker_done`, which a stalled worker never sends, so every Qwen task gets both rules below.

Every Qwen spec contains these run rules:
- Wrap every shell command in `timeout -k 5s <seconds>`: at most 600 for a full build or test run, 120 for a single test.
- Run commands in the foreground. No background jobs, and never end the turn while a command it depends on is still running.
- Run only the commands the spec names, plus the builds and tests needed to check its own changes. No extra verification it invents itself (mutation testing, fuzzing, benchmarks, repeated full reruns) unless the spec asks for it.
- Tests that involve threads, sockets, pipes, signals or waiting use bounded waits inside the test, so a bug fails the test instead of hanging it.
- When a command times out, or the same failure comes back twice, do not rerun it unchanged: rerun only the failing test with `-- --exact --nocapture` (or the equivalent) under `timeout`, or report the problem in `worker_done`.
- Before reporting, check with `ps` that nothing it started is still running, and kill leftovers.

The supervisor watches the worker: the Codex lead watches its own Qwen in lead mode, and the main agent watches Qwen jobs it dispatches directly.
- Check every 5 minutes until `worker_done`:
  - Did the `orca orchestration worker-read --environment local --dispatch <id> --limit 8` output move on since the last check?
  - Which commands are running and for how long? Use `ps -eo pid,ppid,etime,pcpu,args` in WSL, and `/proc/<pid>/task/*/comm` for the threads still alive in a test binary.
- Count a stall when any of these happens:
  - The output has not moved for 5 minutes and no command is running. Tell the worker to continue in the foreground.
  - A command hung (see the next bullet).
  - The worker slipped back into verification the spec did not ask for. Tell it to stop and return to the spec.
- If the worker has waited on one command for more than 5 minutes and has fewer than 3 stalls, check whether the command itself is hung:
  - Signs of a hang: a test binary near 0 % CPU whose threads do not change; a process waiting for input that will never come; a command without a timeout; leftover processes holding a port, file or device it needs.
  - If it is hung: kill it with its children and any leftover test processes, and count a stall. Then `send` the worker the command, where it hung, the likely cause and what to do next. For example: reproduce the single test under `timeout -k 5s 120 … -- --exact --nocapture`, fix the wait, then rerun the full suite.
  - A command that is slow but progressing (CPU in use, output or threads changing) is left alone.
- Kill only the command that hangs and its leftover processes, never the worker agent itself (no `worker-stop` or `worker-abandon`).
- `orca orchestration send` queues the message. The worker sees it only when its current tool call or reply ends, so a worker stuck in a hanging command never receives it. To reach a stuck worker:
  - Stuck in a command: kill the hanging command first, then `send`. Ending the command ends the tool call, so the worker reads the queued message next.
  - Not in a command, but generating without progress: interrupt it with `orca terminal send --terminal <handle> --interrupt --text "<short instruction>" --enter`. The handle is the `terminal=` field in `worker-list`. Not tried yet on this machine; check with `worker-read` that the worker took the instruction.
  - Idle (it ended its turn): a plain `send` reaches it.
- On the third stall, kill the hanging command if there is one, `send` the worker to stop editing and report what it has via `worker_done`, then finish the task yourself:
  - In lead mode the Codex lead writes the remaining code, overriding "the lead does not write code".
  - For a direct job the main agent finishes it itself or escalates it as in "Who does what".
  - The report says that the supervisor took over, and what changed before and after.
- Also kill leftover processes from a worker that stalled, even when it recovers.

### Reviewing Qwen's code: Codex lead mode

- Use lead mode when checking Qwen's code needs real judgement: protocol and wire formats, kernel interfaces, concurrency, anything where passing tests prove little. Routine Qwen work (UI, scripts, parsers, tests, mechanical edits) is dispatched directly and checked by the main agent, as in the last bullet. If reviewing and correcting Qwen would likely cost more than writing the code, route the task to Codex or Claude directly instead.
- Hand the task to Codex as lead. The lead does not write code: it starts Qwen itself with `worker-start --agent opencode` in the same worktree, reviews the diff against the spec, plan and relevant kernel or protocol sources, reruns the acceptance commands, and sends fix requests straight to Qwen. Fix requests are self-contained (file:line, input, wrong result, required change, tests to add, acceptance commands). At most three fix-and-review cycles after the initial review, stopping early once it passes or further retries are unlikely to help; then the lead reports via `worker_done`, starting with "通过" (passed, with the last acceptance result lines) or "未解决" (unresolved, with the remaining issues).
- The lead spec contains: these steps; the stall watch and takeover from "Keeping Qwen from stalling"; that nobody commits; that if Orca refuses `worker-start` the lead reports the exact error instead of working around it; the full Qwen task spec to pass on verbatim; and the review basis (plan and design sections, relevant source paths).
- The main agent does not relay or second-guess review comments, and does not redo the line-by-line review. Before merging it reruns the acceptance commands and checks `git status` / `git diff --stat` for files outside the task's scope and for edited or deleted tests.
- Orca blocks messages between peer workers, but a Codex lead can start its own Qwen worker and `send` fix requests to it by its dispatch ID (verified 2026-12-07 on USB passthrough Task 6: one fix round, then "通过"). If that ever fails, fall back to the main agent relaying the lead's comments verbatim.
- Small Qwen jobs the main agent dispatches directly (no Codex lead) are checked by the main agent: read the diff, rerun the acceptance commands, use `send` for small fixes. Never pass a worker's claims to the user unverified.
