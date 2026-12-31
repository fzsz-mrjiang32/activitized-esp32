# 内置 App ELF 化：驻留型外置应用与固件瘦身 — 简单增量 PRD

- 作者：许清楚（Xu）
- 项目：`fzsz-mrjiang32/activitized-esp32`（本地 `/workspace/activitized-esp32`）
- 档位：简单增量 PRD（只定义本轮增量需求、契约与验收，不包含业务代码实现）
- Language：简体中文；固件语言 C++17（Arduino / PlatformIO，env `esp32s3`）；测试编排 Python 3 + 宿主机 g++ + qemu-xtensa
- Project Name：`resident_elf_apps`
- 原始需求复述："那旧的呢 怎么不看看旧的问题？所有 APP 都得走这一套模型。而且最好把一些 APP 做成 elf，节省固件空间。"
  - 「旧的问题」的合规审计由 QA 并行产出 `docs/legacy-app-audit.md`，本 PRD 只立项"审计发现按严重度修复"这一条需求项，不重复其细节。
  - 本 PRD 主体：**把部分内置 App 做成外置 ELF 应用（驻留型），节省固件空间**。
- 前序依赖（不在本文重复其设计）：`docs/prd-elf-loader.md`（ELF32 加载/重定位/卸载、一次性 `elfrun`）、`docs/prd-ext-app-store.md`（`appmgr`、内嵌 `.act.meta`/`.act.icon`、商店下载校验闭环、`.part/.bak` 事务）。

## 1. 事实基础（已核实，实现前不再另行调查）

1. ELF 基础设施已就绪：`src/elf_loader.*` 支持 ET_DYN Xtensa ELF32 加载/重定位/卸载（重定位白名单 NONE/GLOB_DAT/RELATIVE）；`include/act_module_api.h` 的 `ActModuleApi` 当前 ABI v1（`abi_version`、宿主 `log_write` 等函数指针表）。当前执行模型是**一次性调用**：`act_module_entry` 返回即 `elfUnload`，无生命周期驻留。
2. 真机硬约束：ESP32-S3 无 MMU，PSRAM 不可执行；可执行内存只能 `heap_caps_malloc(MALLOC_CAP_INTERNAL|MALLOC_CAP_EXEC)`（内部 RAM，可用量以架构实测为准）。结论：**同一时刻只驻留栈顶的 1 个 ELF App**（进入驻留宿主 Activity 时加载，退出 destroy 时卸载），不允许多个 ELF App 同时驻留。
3. 现有 `App` 是 C++ 结构体（create/destroy/resume/pause/draw/event/onIntent/onResult + tickMs），`Canvas` 继承 Adafruit_GFX。跨 ELF 边界传 C++ 对象/虚表不可靠 → 必须为 ELF App 定义**稳定 C ABI 函数指针表**；文本绘制依赖宿主字体系统（BMFont/CNFont），ELF 只传文本与坐标。
4. Launcher 静态测试断言（已读 `tests/test_intent.py` 核实）：
   - 第 110 行：`apps_launcher.cpp` 必须同时包含 `"AppRegistry::launcherAt"` 与 `"mgr.startActivity(Intent(IA_OPEN"` 字面量。**组合渲染可满足**：保留 launcherAt 渲染内置条目，追加外置 ELF App 条目段落即可。
   - 第 113-115 行：`apps.h` 中每个 `extern const App X;` 都必须在 `registry.cpp` 以 `&X` 注册。因此移除 `calcApp`/`stopwatchApp` 必须**同步移除** `apps.h`（第 14-15 行 extern）与 `registry.cpp`（第 67-68 行，slot 7/8）两处，并重排后续 slot 编号（由架构师核实 slot 语义后处理）。
   - `src/ui.cpp:28-29` 的 `appDisplayName` 名称表含 `{"calc","计算器"}`、`{"stopwatch","秒表"}`，需同步移除。
   - `IC_COUNT == 42` 锁死不可改：`IC_CALC`/`IC_STOPWATCH` 枚举项保留不动（顺序不可变），外置 App 一律用内嵌 `.act.icon`。
5. 候选移植 App（逻辑简单、UI 小）：**秒表**（`src/apps_misc.cpp` 的 `swCreate/swToggle/stopwatchApp`，约 100 行）与**计算器**（`src/apps_calc.cpp`，约 350 行，含表达式计算与切页）。当前 Launcher 入口 21 个（3×3 分页），移除 2 个内置入口后由外置条目补位，README 数字同步更新。
6. 固件空间量化口径：因基线 `src/vless.cpp` 与 espressif32 9.0 不兼容，整固件暂无法链接出 `firmware.bin`。本轮量化用 `xtensa-esp32s3-elf-size` 对被移除源文件对应 `.o` 汇总 text+data，报告"从固件移除约 X KB 代码"；整固件 bin 对比标注为待 vless.cpp 适配后可测（P1）。
7. 风险边界（诚实声明）：外置 ELF App 与 `elfrun` 相同信任级别（全内存权限、无 MMU 隔离），只能靠来源可信 + 模拟器验证；`ActModuleApi` 扩展必须向后兼容（v1 模块继续可跑），采用尾部追加字段 + 显式 size 探测，具体由架构师定稿。

## 2. Product Goals（4 个目标）

1. **内置 App 合规模型全覆盖**：QA 审计报告 `docs/legacy-app-audit.md` 的必修项全部修复，所有 App 行为与上一轮确立的 Activity/Intent/反模式模型一致。
2. **交互式外置 ELF App 驻留模型落地**：定义稳定 C ABI v2 + 驻留宿主 Activity `elfapp`，实现"加载→多轮回调→退出卸载"的完整生命周期，v1 一次性模块不退化。
3. **首批 2 个 App ELF 化并商店上架**：秒表与计算器从固件移除，以 ELF 形式进 `store/packages/`，商店一键安装闭环可用。
4. **固件代码量下降且可量化**：给出 `xtensa-esp32s3-elf-size` 对比数据，"从固件移除约 X KB 代码"写入交付。

## 3. User Stories

1. As a 设备用户，I want 在商店安装"秒表 ELF"，so that 它以独立条目出现在 Launcher 且不占固件空间。
2. As a 设备用户，I want 点击 Launcher 上的"秒表"（外置）进入与原内置版体验一致的界面（启停/重置/计时显示），so that ELF 化对我无感知差异。
3. As a 设备用户，I want 按 BACK 退出外置 App 后其占用的可执行内存被立即释放，so that 设备不会因装了外置应用而变慢。
4. As a 设备用户，I want 在应用管理器卸载"秒表 ELF"后 Launcher 上对应条目消失，so that 已卸载的应用不再残留入口。
5. As a 维护者，I want 秒表/计算器的 ELF 源码保留在 `store_src/` 并可经商店一键安装，so that 移除内置版后功能不丢且可自行找回。

## 4. 需求池（Requirements Pool）

### P0（Must have — 本期必须交付）

1. **ELF 驻留应用 ABI v2**（`ActModuleApi` 向后兼容扩展，方案：尾部追加字段 + 显式 `struct_size`/`size` 探测，v1 模块继续可跑；精确字段由架构师定稿并写进 `act_module_api.h` 注释）：
   - 绘制能力：像素、矩形（填充/描边）、文本（含中文，经宿主 BMFont/CNFont 渲染，ELF 只传 UTF-8 文本与坐标，不携带字体数据）。
   - 事件能力：宿主把内部 Event 翻译为数值事件码传给 ELF：TAP / SWIPE / KEY / KEY2 / CONFIRM / BACK / LONG_TAP / TICK；ELF 返回"事件是否已消费"，BACK 未消费时宿主走默认 finish 流程。
   - 软键盘策略：**默认由宿主提供**（ELF 通过 ABI 声明需要文本输入，宿主弹出统一软键盘并回传结果）；ELF 内自绘键盘仅作架构师备选，若采纳必须在 README 写清体验差异（无宿主输入法、按键拦截归属等）。
2. **`elfapp` 驻留宿主 Activity**：注册进 `AppRegistry`；生命周期 = 进入时读包路径（`Intent.data`）加载 ELF → 调 ELF create → 事件循环逐个翻译分发 → draw 委托 ELF 绘制回调 → destroy 时调 ELF destroy 并 `elfUnload` 释放全部可执行/数据/栈内存，断言零泄漏。约束：同一时刻仅栈顶 1 个 ELF App 驻留；可执行内存 `MALLOC_CAP_INTERNAL|MALLOC_CAP_EXEC`，分配失败时给出可读错误并正常退出（不崩整机）；加载/运行异常（预检失败、入口缺失）均显式报错。
3. **Launcher 组合渲染外置条目**：内置条目仍走 `AppRegistry::launcherAt`（保留静态测试字面量 `"AppRegistry::launcherAt"` 与 `"mgr.startActivity(Intent(IA_OPEN"`），在其后追加"已安装 ELF App"段落（数据源 `appPkgsScan`）；条目显示内嵌 `.act.icon` 40×40 图标 + `.act.meta` 名称；点击外置条目执行 `mgr.startActivity(Intent(IA_OPEN, "elfapp", 包路径))`。不得把 ELF App 伪造编译期 `const App*` 塞进 `AppRegistry`。
4. **秒表 + 计算器 ELF 移植**：
   - 源码放 `store_src/`（含构建脚本，沿用既有 objcopy 注入 `.act.meta`/`.act.icon` 打包路径），构建产物进 `store/packages/`，`tools/build_store.py --check` 索引闭环通过。
   - 从固件移除 `stopwatchApp`/`calcApp`：删 `src/apps_calc.cpp`、`src/apps_misc.cpp` 中秒表部分，同步移除 `apps.h` extern、`registry.cpp` 注册（slot 重排）、`ui.cpp` 名称表两项；移除后**用户没装就没有该功能**，README 必须明说此体验降级，并保持商店一键安装可找回。
5. **内置 App 合规审计必修项修复**：按 `docs/legacy-app-audit.md`（QA 并行产出）的严重度分级修复其"必修/阻塞"级发现；本 PRD 不复制其条目，实现以该报告为需求来源，修复结果纳入验收⑤。
6. **上一轮信息级遗留清零**：`store_proto` 去重快捷路径补 `version`/`name` 与内嵌元数据的一致性校验（当前只比 size+sha256）；compliance 测试中 AP-02（静默密码回退）/AP-10（`.part` 泄漏）规则收紧到上一轮 PRD 全量口径。

### P1（Should have — 紧随 P0）

1. 更多 App ELF 化候选评估：天气、电量、时间同步、阅读、笔记（按体积/依赖复杂度/网络耦合度出评估清单与建议顺序，本期不实现）。
2. ELF App 更新提示：appmgr 详情页对比商店索引同 `id` 版本，提示"可更新"（复用既有 `.bak` 事务更新）。
3. 固件整链接后真实 bin 大小对比自动化：待 `src/vless.cpp` 适配 espressif32 9.0 后，把"整固件 firmware.bin 移除前/后字节数对比"加入测试或脚本。

### P2（Nice to have — 仅记录结论）

1. ELF App 多实例/后台驻留：受 `MALLOC_CAP_EXEC` 内部可执行 RAM 有限约束，**基本不可行**，本轮不实现、不预留接口；仅在此记录结论，避免后续重复评估。

## 5. 非目标（Non-goals）

1. 把完整 C++ `Canvas`/`Adafruit_GFX` 直接暴露给 ELF（只提供窄 C 回调）。
2. 多个 ELF App 同时驻留或后台驻留（见 P2 结论）。
3. 无 MMU 环境下的进程隔离/内存沙箱——ELF App 与 elfrun 相同信任级别，靠来源可信 + 模拟器验证兜底。
4. 未签名模块的自动执行（沿用 elfrun/商店既有确认与校验链路，本轮不引入自动执行）。

## 6. 验收标准（可量化）

1. `python3 tests/run_all.py` 全绿，且新增至少 1 组"ELF App 驻留集成"测试（qemu-xtensa 真跑：加载 ELF App → 模拟事件序列（TAP/KEY/TICK/BACK）→ 断言 ELF 收到事件码、宿主收到绘制调用、内部状态正确 → destroy+unload 后泄漏计数为 0）。
2. 秒表/计算器 ELF 在 qemu-xtensa 集成测试中按键序列产生正确结果：秒表（启动→暂停→复位，计时值/显示状态符合预期）；计算器（按键计算 `23+19*2` 结果正确显示）。
3. 固件移除后 `xtensa-esp32s3-elf-size` 对被移除源文件 `.o` 的 text+data 汇总对比数据（"从固件移除约 X KB 代码"）写入交付说明。
4. 商店 `tools/build_store.py --check` 通过，索引含 2 个新 App（秒表、计算器）且 size/sha256/元数据一致。
5. 内置合规审计必修项修复后 `run_all.py` 通过，且针对审计必修项的专项断言（由 QA 报告给出的可测条目）通过。
6. README 更新（外置 ELF App 交互说明、固件空间说明、内置版/外置版对比表、未安装功能降级提示）并过仓库文风测试。

## 7. 默认假设与待确认项（均给默认结论，不阻塞开工）

1. **软键盘默认由宿主提供**；ELF 内自绘键盘仅为架构师备选，采纳时必须在 README 写清体验影响。
2. **ELF App 的所有文本绘制必须经宿主 ABI**（BMFont/CNFont 属宿主），ELF 不内嵌字体。
3. **秒表/计算器从 Launcher 移除后由已安装外置条目补位**；未安装时该入口消失（体验降级已写明并可在商店找回）。
4. **同一时刻仅 1 个 ELF App 驻留**（栈顶），进入即加载、退出即卸载，无后台保活。
5. **ABI v2 兼容策略**：尾部追加字段 + 显式 size 探测；v1 一次性模块（含 elfrun 与存量测试模块）行为与测试结果不退化。
6. **量化口径**：本轮以 `.o` 级 text+data 汇总报告节省量；整固件 bin 对比列为 P1（阻塞于 vless.cpp 适配）。
7. **slot 与枚举**：`registry.cpp` slot 重排方案、`IC_CALC`/`IC_STOPWATCH` 枚举保留不删（`IC_COUNT==42` 锁死），由架构师核实 slot 语义后实施。
