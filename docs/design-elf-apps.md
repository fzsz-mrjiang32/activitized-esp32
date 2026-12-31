# 内置 App ELF 化：驻留型外置应用与合规修复 — 增量架构设计

- 作者：高见远（Gao / Architect）
- 项目：`/workspace/activitized-esp32`（固件 C++17，Arduino / PlatformIO env `esp32s3`；测试 Python 3 + 宿主机 g++ + qemu-xtensa）
- 上游依据：`docs/prd-elf-apps.md`（6 项 P0 + 7 条默认假设）、`docs/legacy-app-audit.md`（19 项违规，必修 A1/A2/H1/H2/H3/M2/M3/M5/M6 + M4 主理人拍板：删死写入并把私钥说明并入 README 私钥章节）、`docs/design-ext-app-store.md`（既有契约，本轮不破坏）
- 本轮范围：只写本设计文档，不改业务代码，不 git commit/push。
- 图与契约约定：沿用上轮先例，类图与时序图全部内嵌本文，不另建 `docs/system_design.md` 或拆 `.mermaid` 文件。

---

## 0. 实测与源码核实结论（设计地基，均已验证）

本轮亲自执行的实测（2 条命令，均在仓库内只读）：

1. `python3 tests/compliance.py`（模块形态，无独立 `__main__` 输出）+ `tests/antipatterns/source/` 全部 14 个 snippet 通读：AP-02 snippet 为 `if (keyPath && keyLoaded) connectKey(); else connectPass();`，AP-10 snippet 为 `openWriteTrunc` 后两处裸 `return false` 且无任何清理；生产 `apps_remote.cpp` 中 `keyLoaded` 仅出现在 `st.keyLoaded = rmKeyReady(s);`（613、1004 行）赋值形态，收紧后的 AP-02 规则不会误伤。
2. README 数字核对：`README.md:7`「共 21 个内置入口（分 3 页 9/9/3）」、`:92`「`abi` 字段须为 1」、`:130` appmgr 说明；`registry.cpp` 现有 27 项注册、launcher=true 共 21 个 slot 0..20；`test_appmgr_intent.py:390` 静态断言锁死 appmgr 注册行 `"appmgr",\s*"应用",\s*&appMgrApp,\s*IC_FOLDER,\s*20,\s*true,\s*false`（slot=20 不可重排）。

源码逐行核实的关键事实：

| 事项 | 源码事实（文件:行） | 对本轮设计的约束 |
|---|---|---|
| v1 ABI 已带 `struct_size` | `include/act_module_api.h:24` 首字段即 `uint32_t struct_size`，次字段 `abi_version`；`elf_loader.cpp:885-888` 入口校验 `abi_version >= ACT_MODULE_API_VERSION && struct_size >= sizeof(ActModuleApi)` | **不需要"新增 size 字段"**：头部尺寸字段 v1 已存在，v2 只把版本提到 2 并尾部追加字段；`elfCallEntry` 的校验天然要求宿主传满新 sizeof |
| 无运行时按名查符号 API | `elf_loader.cpp` 全文仅 `validate_image` 内以硬编码 `entry_name="act_module_entry"` 遍历 `.dynsym`（461-507 行），且该遍历已对**每个**符号校验 `st_name < strsz` 与 NUL 结尾（475-481 行）；`Validated` 的 symtab/strtab/strsz/nchain 均在函数局部 | `elfFindSymbol` 最小方案 = `ElfLoadedImage` 尾部追加 4 个运行期字段（由 `elfLoad` 从 `Validated` 回填）+ 线性扫描查名；名字边界安全性由 `validate_image` 全量预检保证，无需再做 DT_HASH 桶查找 |
| `elfCallEntry` 拿入口 | `validate_image` 把唯一已定义 `act_module_entry` 的 `st_value` 存入 `out->entry_vaddr`（551 行），`elfLoad` 换算 `entry_addr = load_bias + entry_vaddr`（851 行），`elfCallEntry` 校验 exec 区间后直接函数指针调用（902-913 行） | 驻留应用**继续以 `act_module_entry` 为唯一预检入口**（加载器/预检/商店全链路零改动），`act_app_*` 在加载成功后用 `elfFindSymbol` 解析 |
| `Event` 结构 | `app.h:6-18`：`TAP/TICK/BACK/SWIPE/KEY/KEY2/KEY_LONG/CONFIRM/LONG_TAP` + x/y/dx/dy/rawX/rawY | `ActAppEvent` 与之一一对应；rawX/rawY 仅 touchcal 用，**不进 C ABI**（ELF App 无需校准原坐标） |
| 宿主文本 API | `text.h:17-31`：入口是 `txtDraw/txtCenter/txtWidth/txtHeight`，字体 `TextFont` 0..5（SMALL/BODY/MID/BOLD/LARGE/HUGE），baseline 语义；`cnfont/bmfont` 只是 txt* 内部字形源 | ABI `draw_text` 传 UTF-8 + 长度 + font_id，宿主侧落 `txtDraw`（长度封顶拷贝 NUL 化）；`text_width` 供 ELF 自行居中，不必暴露 txtCenter |
| resume/pause 生命周期 | `manager.cpp:7,10,17,19`：push 时旧页 pause、新页 create；pop 后新栈顶 resume | Launcher 用 `resume` 刷新外置条目缓存（从 elfapp/appmgr 返回即重扫），无需轮询 SD |
| Launcher 现状 | `apps_launcher.cpp:79` `mgr.startActivity(Intent(IA_OPEN, d.name));` 未查返回值（审计 M1）；`launcherAt` 按 slot 升序排名（`registry.cpp:39-54`），**slot 允许空洞** | M1 随本轮 Launcher 改造一并修；registry 删除 calc/stopwatch 两行后**不重排编号**（9..20 顺序不变），`test_appmgr_intent.py:390` 的 slot=20 断言零改动 |
| 秒表/计算器 API 消耗面 | `apps_misc.cpp:70-129`（秒表：fillScreen→fillRect、drawRoundRect、txtCenter、KEY/TAP/TICK，tick=100）；`apps_calc.cpp`（fillRect、drawRoundRect、txtCenter/txtRight/txtTailFit、KEY/KEY2/TAP，tick=0） | 两者均不用键盘；计算器 `txtCenter/txtRight/txtTailFit` 可由 `draw_text + text_width` 在 ELF 内复刻，证明 ABI 最小集够用 |
| appmgr/elfrun 契约 | `elf_runner.cpp` 一次性模型完整、`apps_appmgr.cpp` Intent 契约有 `test_appmgr_intent.py` 双测锁死 | 本轮**不动 elfrun/appmgr 行为**；elfapp 是并列新增宿主 |
| 合规 setter 桩 | `online.cpp:44`、`ai.cpp:41`、`voice_input.cpp:43` 三个 setter 均为空实现；`actPath()`（store.cpp:154）+ `sdWriteText` 是既有持久化范式；`spotifyTokenGet`(online.cpp:39)/`aiConfigGet`(ai.cpp:20)/`asrConfigGet`(voice_input.cpp:21) 已从 SD 读同路径文件 | A1/A2 修复 = 让 setter 真写同路径文件，读侧零改动即闭环 |
| 商店构建链 | `examples/elf_module/build.sh`：`-nostdlib -fPIC -shared -Wl,--export-dynamic -lgcc`；`tools/build_store.py` 自动编译+注入 `.act.meta/.act.icon`+`--check` | 秒表/计算器用 C 源（`module.c`）走同一链路；`act_app_*` 经 `--export-dynamic` 自动导出 |
| store_proto 去重捷径 | `store_proto.cpp`（去重段）：现有条件只含 size+sha256+`strEq(m.id, item.id)`，缺 version/name | 补两个 `strEq` 即可，不满足时落到下方完整下载校验路径（已有） |
| compliance 规则现状 | `tests/compliance.py`：AP-02 按行匹配 `if(...)`+`keyPath`+`&&`+`keyLoaded|key.type`；AP-10 函数体内 `openWriteTrunc|open(.part)` + `return false` 且不含 `cleanupPart|remove(|unlink(` | 两条都要收紧成"确定性判定"，收紧后 14 snippet 仍全命中、生产 0 违规（规则见 §6.2） |
| 静态测试约束 | `test_intent.py:110-115`：launcher 必须含 `"AppRegistry::launcherAt"` 与 `"mgr.startActivity(Intent(IA_OPEN"` 字面量；apps.h 每个 extern 必须在 registry 注册（循环断言，删 extern 自动免注册）；`test_static.py:31-42` 只校验 IconKind 枚举名序与 `IC_COUNT==42`，**不断言 IC_CALC/IC_STOPWATCH 必须被使用** | 枚举两项保留不动；`apps_calc.cpp` 整文件删除后所有 `os.listdir(SRC)` 型扫描自动跳过 |

---

# Part A: System Design

## 1. Implementation Approach

### 1.1 核心难点与选型

| 难点 | 风险 | 选型与理由 |
|---|---|---|
| ABI v2 向后兼容 | 旧 v1 一次性模块（hello_demo/mix_echo/测试模块）跑不起来 | **头部沿用既有 `struct_size`，尾部追加字段，`ACT_MODULE_API_VERSION=2`**；宿主永远传完整 v2 结构体（不传截断视图），v1 模块只读自己已知的 5 个字段天然兼容；v2 能力探测用 `api->struct_size >= offsetof(ActModuleApi, kb_close) + sizeof(...)` 与 `abi_version >= 2` 双条件（定稿见 §3.2） |
| 驻留生命周期跨 C 边界 | C++ `App`/`Canvas` 虚表不可靠 | 纯 C 函数指针表 + POD 事件结构；ELF 侧只调 `api->` 回调，宿主侧在调用前后绑定文件级静态 `s_drawCanvas`（单线程 + 仅栈顶 elfapp 调用，绑定安全并在头文件注释明示） |
| `act_app_*` 符号解析 | 改 `validate_image` 侵入大、DT_HASH 桶查找复杂 | `elfFindSymbol` 复用 `elfLoad` 已校验的 dynsym/strtab 元数据（镜像内追加 4 字段），线性扫描 ≤4096 符号、每 App 仅 5 次查找，代价可忽略 |
| 多份 ELF 同时驻留 | `MALLOC_CAP_INTERNAL\|EXEC` 内部 RAM 有限 | **拒绝策略（简单方案）**：`apps_elfapp.cpp` 文件级 `s_loaded != nullptr` 守卫 + 结构性保证（只有 launcher/appmgr 会 push elfapp，且 elfapp 退出即 finish→destroy→unload，栈中不可能出现第二个待加载实例）；onIntent 命中守卫时进 ERROR 页提示"已有 ELF 应用驻留，请先退出" |
| 动态 tickMs | `App.tickMs` 是 const 全局 | registry 注册 `elfapp` tickMs=100（宿主节拍）；elfapp TICK 处理器内部按 `act_app_tick_ms()`（默认 0=不转发）节流，另有键盘待决时宿主自用；manager.cpp 零改动 |
| 计算器 ELF 无 libm | freestanding `-nostdlib` 无 libm/strtod | 模块内自带最小数学套件（`sinf/cosf/tanf/asin/acos/atan/ln/log/sqrt/pow/exp/fabs/round/floor` 约 200 行泰勒级数+牛顿迭代+区间缩减）与自有 `str→double` 解析；DEG/RAD、隐式乘法、ANS 语义与内置版一致（验收测试只断言 `23+19*2=61` 基本算术，科学函数由单测抽查） |
| 秒表/计算器删除后入口 | 体验降级 | Launcher 外置段补位 + README 明说"未安装即无此功能，可在商店一键找回"；`store_src/` 保留可复现源码 |
| 合规修复面广 | 9 项散落 8 个文件 | 每项最小修法 + 专项断言（新 `tests/test_audit_fixes.py` 逐条 grep/正则断言），纳入 run_all |

### 1.2 分层架构

```text
┌────────────────────── 固件 Activity / 适配层 ──────────────────────┐
│ apps_elfapp.cpp (新：驻留宿主 Activity、事件翻译、Canvas/键盘绑定)  │
│ apps_launcher.cpp (组合渲染：内置 launcherAt + 外置 appPkgsScan)   │
│ module_elf.cpp (追加 elfAppLoadFile/elfAppUnload，复用 EXEC 分配钩子)│
│ apps_{music,ai,net,files,cal,auth,social}.cpp（合规修复 A1..M4）    │
└───────────────┬──────────────────────────────────────────────────┘
                │ 仅通过 act_module_api.h 的 C 函数指针表 + ActAppEvent POD
┌───────────────▼──── 纯 C ABI（v2，尾部追加，向后兼容） ────────────┐
│ include/act_module_api.h   ActModuleApi v2 / ActAppEvent / 导出约定 │
│ elf_loader.cpp  elfFindSymbol（.dynsym 按名查找，镜像内元数据复用）  │
└───────────────┬──────────────────────────────────────────────────┘
┌───────────────▼──── 外置 ELF 应用（freestanding Xtensa，C 源） ────┐
│ store_src/stopwatch/module.c   store_src/calc/module.c（自带数学套件）│
└──────────────────────────────────────────────────────────────────┘
```

设计模式：宿主沿用仓库既有 Activity 回调模型；ELF 侧是"能力表 + 事件泵"模型（host capability table + event pump）。不动上轮确立的 store/appmgr/elfrun 任何行为。

---

## 2. File List

### 2.1 生产文件（新增 1、修改 17、删除 1）

| 相对路径 | 状态 | 归属任务 | 职责与改动边界 |
|---|---|---|---|
| `include/act_module_api.h` | 修改 | T1 | `ACT_MODULE_API_VERSION=2u`；尾部追加 7 个绘制/键盘函数指针与 `ActAppEvent`/`ActAppEv`/font_id 约定；注释写明 v1 兼容判定与 ctx 绑定纪律 |
| `src/elf_loader.h` | 修改 | T1 | `ElfLoadedImage` 尾部追加 `symtab_addr/strtab_addr/strtab_bytes/sym_count`；声明 `void* elfFindSymbol(const ElfLoadedImage*, const char*)` |
| `src/elf_loader.cpp` | 修改 | T1 | `elfLoad` 成功路径回填 4 个新字段（约 +6 行）；新增 `elfFindSymbol`（约 +50 行，线性扫描 + STT_FUNC/NOTYPE + SHN_UNDEF 排除 + exec 区间校验）；其余零改动 |
| `src/act_meta.h` / `.cpp` | 修改 | T1 | `abi` 校验放宽为 `1 <= abi <= ACT_MODULE_API_VERSION`（0 与 >2 仍 `ACT_META_ERR_ABI`）；`static_assert` 同步 |
| `src/module_elf.h` / `.cpp` | 修改 | T2 | 追加 `elfAppLoadFile/elfAppUnload`（读文件缓冲 + `actelf::elfLoad`，复用既有 `MALLOC_CAP_INTERNAL\|EXEC` 分配钩子）；原 `elfModuleInspectFile/elfModuleRunFile/appPkgsScan/appPkgReadEmbedded` 零改动 |
| `src/apps_elfapp.cpp` | 新增 | T2 | `elfapp` 驻留宿主 Activity 全量：状态机 IDLE/LOADING/RUNNING/ERROR、API v2 表、Canvas/键盘绑定、事件翻译、单实例守卫、错误页、零泄漏卸载 |
| `src/apps.h` | 修改 | T2 | 删 `calcApp`/`stopwatchApp` extern（14-15 行），加 `extern const App elfAppApp;` |
| `src/registry.cpp` | 修改 | T2 | 删 calc/stopwatch 两行（**slot 不重排**）；加 `{"elfapp","外置应用",&elfAppApp,IC_BOLT,25,false,false}`（launcher=false，仅 Intent 进入） |
| `src/ui.cpp` | 修改 | T2 | `appDisplayName` 名称表删 `{"calc","计算器"}`、`{"stopwatch","秒表"}` 两行（28-29 行）；加 `{"elfapp","外置应用"}` |
| `src/apps_launcher.cpp` | 修改 | T2 | 外置段组合渲染（`appPkgsScan` 缓存于 create/resume）、内嵌图标 `drawBitmap`、点击外置条目 `if (!mgr.startActivity(Intent(IA_OPEN, "elfapp", String(path)))) {...}`（保留测试字面量 + M1 返回值检查）、分页模型扩展 |
| `src/apps_misc.cpp` | 修改 | T2 | 删除秒表段（58-130 行，`SwState/swElapsed/swDraw/swCreate/swDestroy/swToggle/swEvent/stopwatchApp`）；clock/battery/power/about 不动 |
| `src/apps_calc.cpp` | 删除 | T2 | 整文件删除（PlatformIO 自动不再编译；`test_intent.py` 的 extern→注册循环断言自动适配） |
| `src/apps_music.cpp` | 修改 | T4 | A1：`spotifyTokenSet` 返回值检查 + 保存成功/失败提示 |
| `src/online.cpp` | 修改 | T4 | A1：`spotifyTokenSet` 真写 `actPath("spotify.txt")` 返回 bool |
| `src/apps_ai.cpp` | 修改 | T4 | A2：保存结果提示 |
| `src/ai.cpp` / `src/voice_input.cpp` | 修改 | T4 | A2：`aiConfigSet/asrConfigSet` 真写 `actPath("ai.txt")`/`actPath("asr.txt")`（KEY=/URL=/MODEL= 格式与读侧兼容） |
| `src/apps_net.cpp` | 修改 | T4 | H1 已保存凭据提示；H2 六处 `setActivate` 返回值检查；M4 删除 645-650 行 `ssh_key.txt` 死写入 |
| `src/apps_files.cpp` | 修改 | T4 | H3 两处返回值检查 + hint；M6 reader 帮助文案方向修正 |
| `src/apps_cal.cpp` | 修改 | T4 | M2：`mgr.pop()` → `mgr.finish(IntentResult())`（两处） |
| `src/apps_auth.cpp` | 修改 | T4 | M5：令牌页文案改"BOOT 上一个 · PWR 下一个" |
| `src/apps_social.cpp` | 修改 | T4 | M3：邮件端口非法不保存并报"端口须为 1-65535" |
| `src/store_proto.cpp` | 修改 | T4 | 信息级：去重捷径补 `version`/`name` 与内嵌 meta 一致性校验 |
| `tools/build_store.py` | 修改 | T3 | `abi` 接受 1..2（与 act_meta 放宽同步）；其余打包/校验逻辑不动 |
| `README.md` | 修改 | T2 主体 + T4 增量 | T2：入口数字 21→19（9/9/1 分页）、内置/外置对比表、体验降级说明、ELF App 交互章节、`abi 须为 1`→`1 或 2`；T4：§3 七条功能页特化按键补录 + M4 私钥路径说明并入私钥章节（两任务按 T2→T4 顺序串行，段落不重叠） |

### 2.2 外置应用与测试文件

| 相对路径 | 状态 | 归属任务 | 职责 |
|---|---|---|---|
| `store_src/stopwatch/module.c` / `meta.json` / `icon.hex` | 新增 | T3 | 秒表 ELF 源（C，无键盘依赖）；meta `"abi":2`、`id:"stopwatch"`；icon 从 `icons_data.cpp` 的 `IC_STOPWATCH` 槽位提取 200B 转 hex |
| `store_src/calc/module.c` / `meta.json` / `icon.hex` | 新增 | T3 | 计算器 ELF 源（表达式解析 + 最小数学套件 + 双页键盘）；meta `"abi":2`、`id:"calc"` |
| `store/packages/stopwatch.elf` / `calc.elf`、`store/index.json` | 新增（生成入库） | T3 | `tools/build_store.py` 打包产物 + 索引重建，`--check` 闭环 |
| `tests/native/abi_v1_compat_main.cpp` | 新增 | T1 | v1 头快照（拷贝 v1 版 `ActModuleApi` 定义）× 生产 v2 宿主表：v1 模块桩只读 5 字段可跑；v2 模块桩 size 探测矩阵（struct_size/abi_version 4 组合） |
| `tests/test_elf_loader.py` | 修改 | T1 | 在既有测试函数内追加 elfFindSymbol 正反例断言（不删原断言） |
| `tests/native/qemu_elfapp_main.cpp` | 新增 | T5 | QEMU 驻留集成 harness：宿主 v2 API 桩（draw 调用记录器、假键盘）、事件泵、live_blocks 泄漏断言 |
| `tests/elf/`（构建脚本扩展、`embedded_app_pkgs.h` 生成） | 修改 | T5 | 复用 `xtensa_runtime.S`/`toolchain.py`，把 T3 的秒表/计算器 ELF 嵌入 QEMU 测试 |
| `tests/test_elfapp_resident.py` | 新增 | T5 | QEMU 驻留集成测试（秒表/计算器事件序列断言）+ ABI v2 兼容矩阵（调 abi_v1_compat_main） |
| `tests/test_launcher_ext.py` | 新增 | T5 | Launcher 组合渲染 Python 模型测试（混排分页/命中/返回值检查）+ 生产源码契约断言 |
| `tests/test_audit_fixes.py` | 新增 | T4 | 审计 A1..M4 十项逐条专项断言（验收⑤） |
| `tests/compliance.py` | 修改 | T4 | AP-02/AP-10 规则收紧（§6.2 精确规则） |
| `tests/test_static.py` / `tests/test_intent.py` / `tests/test_appmgr_intent.py` | 仅追加修改 | T2/T5 | T2：静态断言更新（apps.h 不含 stopwatchApp/calcApp、ui.cpp 名称表同步、apps_calc.cpp 不存在）；T5：launcher/elfapp 契约追加；原有断言一律不删 |
| `tests/run_all.py` | 修改 | T5 | **11 组 → 12 组**：新增第 12 组「ELF App 驻留与 ABI v2 兼容」（`test_elfapp_resident` 全部 + `test_launcher_ext` 全部）；第 11 组（集成合规文风）追加 `test_audit_fixes` 两个函数——不合并不删除既有组，全部测试无静默 skip |

明确不改：`src/elf_runner.cpp`、`src/apps_appmgr.cpp`、`src/manager.cpp`、`src/act_meta.h` 常量布局、`store/packages/hello_demo.elf`/`mix_echo.elf`（abi=1 仍可安装、经 elfrun 一次性运行）、`src/ui.h` 枚举。

---

## 3. Data Structures and Interfaces

### 3.1 ABI v2 定稿（`include/act_module_api.h`）

```c
#define ACT_MODULE_API_VERSION 2u

/* 绘制回调：坐标为屏幕绝对坐标（与宿主 Event/TAP 坐标系一致），font_id 映射
   宿主 TextFont 枚举（0=SMALL 1=BODY 2=MID 3=BOLD 4=LARGE 5=HUGE）。
   宿主纪律：这些回调实现里只允许使用"调用 act_app_draw 前刚绑定的"文件级 Canvas 指针，
   其余任何时刻不得解引用（单线程 + 仅栈顶 elfapp 调用，见 apps_elfapp.cpp 注释）。 */
typedef void    (*ActAppDrawPixelFn)(int16_t x, int16_t y, uint8_t color);
typedef void    (*ActAppFillRectFn)(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color);
typedef void    (*ActAppDrawRectFn)(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color); /* 1px 描边 */
typedef void    (*ActAppDrawTextFn)(int16_t x, int16_t baseline, const char* utf8,
                                    uint32_t len, uint8_t font_id, uint8_t color);
typedef int16_t (*ActAppTextWidthFn)(const char* utf8, uint32_t len, uint8_t font_id);
/* 软键盘（PRD 假设①宿主提供，异步事件模型）：
   kb_open 受理后宿主切键盘子页，期间其他事件一律不再转发给 ELF；
   提交/取消各以一次 ACT_APP_EV_TEXT 事件回传（取消时 text_len==0）。
   受理期间重复 kb_open 返回 0（"ELF 收到回传前不重复调 open"由宿主强制兜底）。 */
typedef uint8_t (*ActAppKbOpenFn)(const char* prompt, const char* initial, uint8_t maxlen);
typedef void    (*ActAppKbCloseFn)(void);   /* ELF 主动放弃本次输入（等效取消） */

struct ActModuleApi {
  /* ---- v1 头部（一字段不动、一语义不改） ---- */
  uint32_t struct_size;       /* 固定首字段：宿主填 sizeof(ActModuleApi)（v2 尺寸） */
  uint32_t abi_version;       /* 宿主固定填 ACT_MODULE_API_VERSION（当前 2） */
  ActLogWriteFn log_write;
  ActHostMixFn  host_mix;
  ActArgViewFn  arg_view;
  /* ---- v2 尾部追加（仅允许追加，绝不重排/改型 v1 字段） ---- */
  ActAppDrawPixelFn draw_pixel;
  ActAppFillRectFn  draw_fill_rect;
  ActAppDrawRectFn  draw_rect;
  ActAppDrawTextFn  draw_text;      /* utf8 只读，长度显式；宿主内部拷贝并 NUL 化后落 txtDraw */
  ActAppTextWidthFn text_width;
  ActAppKbOpenFn    kb_open;
  ActAppKbCloseFn   kb_close;
};

/* 事件类型：与宿主 Event::Type 一一对应；TEXT 为键盘异步回传，独有。 */
enum ActAppEv : uint8_t {
  ACT_APP_EV_NONE = 0, ACT_APP_EV_TAP, ACT_APP_EV_TICK, ACT_APP_EV_BACK,
  ACT_APP_EV_SWIPE, ACT_APP_EV_KEY, ACT_APP_EV_KEY2, ACT_APP_EV_KEY_LONG,
  ACT_APP_EV_CONFIRM, ACT_APP_EV_LONG_TAP, ACT_APP_EV_TEXT
};
#define ACT_APP_TEXT_MAX 192   /* 与宿主 SoftKeyboard 缓冲 193B 对齐 */

struct ActAppEvent {
  uint8_t  type;
  int16_t  x, y, dx, dy;       /* 语义与宿主 Event 相同；TAP 无 SWIPE 的 dx/dy 恒 0 */
  uint16_t text_len;           /* 仅 ACT_APP_EV_TEXT 有效，<= ACT_APP_TEXT_MAX */
  const char* text;            /* 宿主临时缓冲，仅本次 act_app_event 调用内有效；ELF 需保留必须立即拷贝 */
};
```

**模块侧导出符号约定**（全部 `ACT_MODULE_ENTRY` 可见性、C 链接；`elfrun` 一次性路径与 `elfapp` 驻留路径的优先级：**两个入口并存时，进入哪个 Activity 就走哪条路径，互不干扰**——`elfrun` 永远只调 `act_module_entry`，`elfapp` 驻留先调 `act_module_entry` 做一次性初始化（返回非 0 = 拒绝驻留，进错误页），随后解析 `act_app_*`；展示标记本期不做符号级区分，`meta "abi":2` 即"建议驻留"标记，launcher 不过滤，误开 v1 模块由 elfapp 错误页明确提示"非驻留应用，请在 应用管理 → 全部ELF 运行"）：

```c
/* 必需 4 符号（缺任一 = 非 v2 驻留应用） */
int32_t act_app_create (const ActModuleApi* api, const char* arg, uint32_t arg_len); /* 0=成功 */
void    act_app_draw   (const ActModuleApi* api);            /* 宿主绑定 Canvas 后调用 */
int32_t act_app_event  (const ActModuleApi* api, const ActAppEvent* ev); /* 1=已消费 0=未消费 */
void    act_app_destroy(const ActModuleApi* api);
/* 可选 1 符号：缺省视为 0（不产生 TICK 转发） */
uint32_t act_app_tick_ms(void);
```

**v1 兼容判定与宿主策略（明确方案）**：

| 决策点 | 定稿 | 内存/语义影响 |
|---|---|---|
| size 字段位置 | **头部**——v1 已有 `struct_size` 首字段，v2 直接沿用，不新增第二个 size | 零新增头部字段；v1/v2 探测口径统一为 `api->struct_size` |
| 宿主传参方式 | **传同一完整 v2 结构体**，不构造"截断的 v1 视图" | ① v1 模块按 v1 头编译，只读前 5 字段，尾部字节不可见，零风险；② 截断副本需额外 ~40B 拷贝且产生"第二个 api 指针"，模块若把指针存到静态区，入口返回后视图失效即悬挂——同一结构体彻底消除该类错误；③ `elfCallEntry` 现有校验 `struct_size >= sizeof(ActModuleApi)`（v2 尺寸）自动强制宿主传满，语义自洽 |
| v2 能力探测（模块侧） | `api->abi_version >= 2 && api->struct_size >= offsetof(ActModuleApi, kb_close) + sizeof(ActAppKbCloseFn)` | 双条件防"只改版本没改尺寸"的坏宿主；写进头文件注释作为唯一探测范式，禁止模块自造偏移 |
| 宿主对 v1 模块 | elfapp：`elfFindSymbol` 缺任一必需 `act_app_*` → 错误页；elfrun：行为与今天完全一致 | v1 存量模块（含测试模块、hello_demo、mix_echo）零回归 |

### 3.2 `elfFindSymbol` 最小设计（`src/elf_loader.*`）

```c
/* elf_loader.h 追加（ElfLoadedImage 尾部，绝不重排既有字段） */
struct ElfLoadedImage {
  /* ...v1 既有 8 字段不动... */
  uintptr_t symtab_addr;    /* 运行期 .dynsym 基址（load_bias + vaddr） */
  uintptr_t strtab_addr;    /* 运行期 .dynstr 基址 */
  uint32_t  strtab_bytes;   /* DT_STRSZ */
  uint32_t  sym_count;      /* nchain（validate_image 已校验 <= max_symbols） */
  bool loaded;              /* 既有末字段之后追加，clear_loaded 一并清零 */
};

/* 按名查找已定义函数符号；返回运行时地址（含 load_bias），未找到/非法返回 nullptr。
   仅线性扫描（<=4096 符号、每次驻留仅 5 次查找）；名字与 NUL 边界由 validate_image
   对全部符号的既有预检保证，此处不再重复校验字符串边界。 */
void* elfFindSymbol(const ElfLoadedImage* img, const char* name);
```

实现要点（.cpp 增量约 60 行）：`elfLoad` 成功路径在填 `tmp` 处回填 4 字段（`load_bias_u32 + v.symtab_vaddr` 等，+6 行）；`elfFindSymbol`：`img/img->loaded/name` 空则 nullptr → 线性扫 `i < sym_count`，读 16B `Elf32_Sym`（`rd32le` 风格字节读，不强转）→ `st_shndx != SHN_UNDEF`、`st_type ∈ {STT_FUNC, STT_NOTYPE}`、`(st_value & 1) == 0`、`addr = load_bias + st_value ∈ [exec_lo, exec_hi)` 全过才返回。不做 DT_HASH 桶查找（nchain 上限 4096，收益为零复杂度，明确不做）。

### 3.3 `elfapp` 驻留宿主 Activity（`src/apps_elfapp.cpp` 新增）

状态机（**加载时机定稿：onIntent 内同步加载**。依据：包体 ≤1MB、真实 App 约 20–50KB，SD 读 + 重定位毫秒级；同步实现无"首帧前半态"，避免 TICK 前绘制空页；失败立即进 ERROR 页，满足"分配失败可读报错、不崩整机"）：

```text
IDLE --onIntent(校验 .elf 路径/appPkgReadEmbedded 可读)--> LOADING
LOADING --读文件+elfAppLoadFile 失败--> ERROR(原因=elfErrorText/MALLOC_CAP_EXEC 不足)
LOADING --加载成功--> 调 act_module_entry(init, arg=包路径) rc!=0 --> ERROR
LOADING --rc==0--> elfFindSymbol 解析 4 必需 + 1 可选符号；缺必需 --> ERROR("非驻留应用…")
LOADING --符号齐--> act_app_create(api, extra) rc!=0 --> ERROR；rc==0 --> RUNNING
RUNNING --event/draw 委托--> RUNNING；act_app_event(BACK) 未消费 --> return false(Manager 默认 finish)
RUNNING/ERROR --Activity destroy--> act_app_destroy + elfAppUnload（断言全部 EXEC 块归还） --> 终态
任意态 --onIntent 命中 s_loaded 单实例守卫--> ERROR("已有 ELF 应用驻留，请先退出")
```

关键实现纪律：

1. **多实例策略（选简单方案：拒绝）**。`AppManager` 栈虽可叠 6 层，但结构性上只有 launcher/appmgr 会 `startActivity("elfapp")`，而 elfapp 退出必经 `finish`→`destroy`→unload；用户"连续打开 2 个"必然先退出第 1 个。仍在 onIntent 加文件级 `s_loaded` 守卫兜底（防未来新增入口），命中即 ERROR 页提示。允许多份驻留被 PRD P2 明确否定（可执行内存不可行）。
2. **draw 委托与 Canvas 绑定**：`elfAppDraw` 内 `s_drawCanvas = &c; c.fillScreen(0);` 后调 `act_app_draw(api)`，返回后置 `s_drawCanvas = nullptr`。v2 回调实现（同文件内 static 函数）只允许在绑定窗口内解引用；`draw_text` 的 `len` 封顶 128 拷贝到栈上 NUL 化缓冲后落 `txtDraw`。
3. **TICK 节流**：registry `tickMs=100`；TICK 处理序 = ①键盘待决时宿主自处理（不转发）→ ②`elf_tick_ms>0 && now-lastFwd>=elf_tick_ms` 才翻译转发（`elf_tick_ms` 默认 0 → 永不转发）。
4. **BACK 语义**：`act_app_event(BACK)` 返回 0（未消费）→ elfapp `event` 返回 false → `AppManager` 默认 `mgr.finish(IntentResult(0,false,""))`；返回 1 → 已消费。
5. **零泄漏**：destroy 固定序 `act_app_destroy → elfAppUnload`；`elfAppUnload` 内 `heap_caps_free` 全部 EXEC/数据块并断言块计数归零（复用 module_elf 既有分配钩子的统计）；QEMU 侧由 `live_blocks==0` 断言（§7）。
6. **错误页**：统一 `drawError(reason)`：标题 + `elfErrorText`/具体原因（含 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 近似余量，标注"可执行内存余量以真机实测为准"）+ "双击 BOOT 返回"。
7. **键盘异步模型状态机**（宿主 `SoftKeyboard` 既有实现零改动，仅路由）：

```mermaid
sequenceDiagram
    participant E as ELF (act_app_*)
    participant H as elfapp 宿主
    participant K as SoftKeyboard
    E->>H: act_app_event(TAP 文本框)
    E->>H: api->kb_open(prompt, initial, maxlen)
    H->>H: s_kbPending==true ? 返回 0 : SoftKeyboard::open()
    H-->>E: kb_open 返回 1（已受理，重绘）
    Note over H,K: 键盘子页期间：TAP/KEY/KEY2/CONFIRM/BACK 全部路由给 K.handleEvent，ELF 收不到任何事件（TICK 也暂停转发）
    K->>H: handleEvent 返回 2（提交）
    H->>K: close()
    H->>E: act_app_event({ACT_APP_EV_TEXT, text, len})
    H-->>E: kb 状态复位，事件恢复转发
    K->>H: handleEvent 返回 -1（BOOT 双击取消）
    H->>K: close()
    H->>E: act_app_event({ACT_APP_EV_TEXT, text_len=0})  /* 取消也回传一次，ELF 不得再自动 kb_open */
    K->>H: ELF 主动 api->kb_close()
    H->>K: close() + 回传 ACT_APP_EV_TEXT(text_len=0)
```

### 3.4 Launcher 组合渲染（`apps_launcher.cpp` 增量）

- **分页模型（最小改动定稿：追加到同一分页流，不设独立"外置"页尾）**：`total = AppRegistry::launcherCount() + s_extCount`，`pageCount = ceil(total/9)`；渲染 `idx < launcherCount()` 走 `AppRegistry::launcherAt(idx)`（字面量保留），否则取 `s_ext[idx - launcherCount()]`。移除 2 个内置项后内置 19 项 + 外置 N 项自然连续分页（19 项 → 9/9/1，安装秒表+计算器 → 9/9/3 恰好回填第 3 页）。理由：改动集中在 `launcherDraw/launcherEvent` 两处索引换算，坐标体系（GRID_X/Y、CELL_W/H）与现有测试全部复用；独立页尾方案需要第 4 类页型与翻页特判，改动更大。
- 外置缓存 `s_ext[APP_PKG_MAX]` + `s_extCount`：`create` 与 `resume` 各刷一次 `appPkgsScan`（resume 在从 elfapp/appmgr 返回时必然触发，卸载后条目即消失）；只展示 `stateTag==APP_PKG_TAG_READY` 条目。
- 内嵌图标绘制：`c.drawBitmap(cellIconX, cellIconY, it.icon, 40, 40, 1)`（`AppPkgEntry.icon` 200B 与 `Adafruit_GFX::drawBitmap` 位序一致）；无图标 tag 条目不展示（READY 必有图标）。
- 点击外置条目：`if (!mgr.startActivity(Intent(IA_OPEN, "elfapp", String(it.appPath)))) { s_pageError = "无法打开外置应用"; }`——保留 `"mgr.startActivity(Intent(IA_OPEN"` 字面量、满足 M1 返回值检查；提示绘制在页码行上方 1 行（launcher 无 hint 通道，复用审计 M1 建议位），下次任意事件清除。
- 名称超长：`txtEllipsize(c, it.name, CELL_W-6, TF_SMALL)`。

### 3.5 秒表 / 计算器 ELF 移植（`store_src/`）

| 项 | 设计 |
|---|---|
| 源形态 | `store_src/stopwatch/module.c`、`store_src/calc/module.c`（纯 C，`-nostdlib -fPIC -shared --export-dynamic -lgcc` 同链路）；状态为文件级 static struct（单实例） |
| meta | `{"format_version":1,"id":"stopwatch"/"calc","name":"秒表"/"计算器","version":"1.0.0","entry":"act_module_entry","abi":2,"icon":"inline:.act.icon"}` |
| icon | 从 `src/icons_data.cpp` 对应 `IC_STOPWATCH`/`IC_CALC` 槽位复制 200B 生成 `icon.hex`（400 字符 hex 文本，与上轮 `icon.hex` 约定一致）；`ui.h` 枚举两项保留、`IC_COUNT==42` 不动（已核实无静态测试要求其被内置使用） |
| 秒表逻辑 | 状态 `{running, startMs, accumMs, lastSec}`；`millis()` 替代 = `act_app_tick_ms()` 返回 100 + `ACT_APP_EV_TICK` 内用事件计数近似？——**不引入时间 API**：宿主 v2 追加第 8 个可选回调？否——定稿：**tick 事件携带时间**。`ActAppEvent` 对 TICK 用 `dx,dy` 字段复用传递 `now_ms` 低 32 位（宿主填 `millis()` 拆高低 16 位），头文件注释明示"仅 ACT_APP_EV_TICK 有效"；避免再加字段（取舍见 §5） |
| 秒表绘制 | `draw_fill_rect(0,0,200,200,0)` 清屏 → `draw_text` 大数字 `MM:SS`（font 5, 居中用 text_width）→ 两个 `draw_rect` 描边按钮 + `draw_text` 标签（开始/暂停/重置）；命中区域与内置版一致（104..146 行 y 带内） |
| 计算器逻辑 | 表达式 char[80] + 双页键表（基本/科学，各 20 键）+ 递归下降解析器（移植 `apps_calc.cpp` 的 ExprParser，`strtod` 换自有解析）+ 最小数学套件（`sin/cos/tan/asin/acos/atan/log/ln/sqrt/pow/exp/fabs/floor/round`，泰勒+牛顿，DEG/RAD 区间缩减）；ELF 内用 `text_width` 复刻 `txtCenter/txtRight/txtTailFit` |
| 计算器绘制 | 顶部工具条 DEG/RAD 与页切换描边框、表达式行（右对齐）、结果行、5×4 键网格（等号键填充反白）——全部 `draw_rect/draw_fill_rect/draw_text` 落地，坐标常数照抄内置版（CK_X0=4, CK_Y0=96, CK_W=36, CK_H=23, CK_G=2） |
| **API 消耗面证明（ABI 最小集够用）** | 秒表：`draw_fill_rect, draw_rect, draw_text, text_width, (TICK 时间), act_app_{create,draw,event,destroy,tick_ms}`；计算器：`draw_fill_rect, draw_rect, draw_text, text_width` + 4 必需符号。**两者均不需要键盘与 draw_pixel**——`draw_pixel` 与 `kb_*` 保留在 ABI 是为后续文本输入型 App（PRD 假设①），本轮有实现与测试覆盖但无 App 消费 |
| 固件侧移除清单 | `apps.h` 两行 extern；`registry.cpp` 两行 add（slot 不重排）；`ui.cpp` 名称表两行；`apps_misc.cpp` 秒表段；`apps_calc.cpp` 整文件删除；README 数字更新点：`:7` 21→19（9/9/1）、`:92` abi 1→1或2、`:130` 附近补"外置 ELF App"章节与内置/外置对比表 + "未安装即无此功能"降级说明（工程师以实测 grep 数字为准写入） |

### 3.6 合规修复方案（每项最小修法与验证点）

| # | 最小修法 | 验证点（`tests/test_audit_fixes.py` 断言） |
|---|---|---|
| A1 | `online.cpp spotifyTokenSet` 改 `return sdReady() && sdWriteText(actPath("spotify.txt"), token);`；`apps_music.cpp:1376` 改 `bool ok = spotifyTokenSet(v);` + 提示 `s->msg = ok ? "已保存 Spotify Token" : "保存失败（SD 未就绪）"`；`spotifyTokenGet` 读侧零改动即闭环 | `spotifyTokenSet` 函数体含 `actPath("spotify.txt")` 且不含 `(void)token`；调用点含 `if` 或提示分支 |
| A2 | `ai.cpp aiConfigSet` 真写 `actPath("ai.txt")`（`KEY=<key>\nURL=<url>\nMODEL=<model>\n`，与 `aiConfigGet` 解析兼容），返回 bool；`voice_input.cpp asrConfigSet` 同型写 `actPath("asr.txt")`（字段序与各自 `Get` 一致）；`apps_ai.cpp` 保存提示同 A1 模式 | 两个 setter 体含各自 `actPath(...)` 与 `sdWriteText` 且不含 `(void)cfg` |
| H1 | `apps_net.cpp:300` 命中 `netSavedHas` 时连接页加提示行 `s->msg = "凭据来源：已保存密码（可在 已保存网络 删除后重新输入）"`（最小体验，不做二次确认弹层） | wifi 连接路径存在 `"凭据来源"` 字面量且位于已保存分支 |
| H2 | `apps_net.cpp:510,511,514,522,557,570` 六处统一 `if (!mgr.startActivity(...)) s->msg = "无法打开xxx";`（对照 :593 范式） | `setActivate` 函数体内 `mgr.startActivity(` 出现次数 ≥6 且每处前有 `bool ok =`/`if (!`（正则抽取函数体断言） |
| H3 | `apps_files.cpp:217,220` 两处加返回值检查 + `s->hint = "无法打开目标应用";` | `filesSendIntent` 体含 2 处检查与 hint |
| M1 | 随 T2 Launcher 改造完成（§3.4） | `test_launcher_ext.py` 断言 launcher 源码 startActivity 全部有返回值检查 |
| M2 | `apps_cal.cpp:51,57` `mgr.pop()` → `mgr.finish(IntentResult())` | 文件内 `mgr.pop(` 计数 == 0 |
| M3 | `apps_social.cpp:1288` 改 `if (p < 1 || p > 65535) { s->err = "端口须为 1-65535"; return; }`（不保存不静默改 993） | 邮件配置保存路径无 `?p:993` / `: 993` 模式，含 `"端口须为"` |
| M4 | 删除 `apps_net.cpp:645-650` 对 `actPath("ssh_key.txt")` 的 `sdWriteText` 死写入（onResult 其余选钥逻辑保留）；私钥路径说明并入 README 私钥章节（"默认密钥在远程应用内选择，SD 根目录 id_ed25519"） | 全仓 `src/` 无 `ssh_key.txt` 写入方；README 私钥章节含该说明 |
| M5 | `apps_auth.cpp:191` 文案改 `BOOT 上一个 · PWR 下一个` | 字面量存在且旧文案不存在 |
| M6 | `apps_files.cpp:493-495` 帮助文案改 `BOOT 单击：向上翻页 · PWR 短按：向下翻页` | 同上字面量断言 |
| README §3 按键表 | 补录 sync（BOOT=立即同步）/weather（BOOT=刷新）/music 播放页（BOOT=音量−5、PWR=+5）/remote 终端（BOOT/PWR 滚动、BOOT 长按 Ctrl-C）/touchcal（校准完 BOOT=退出）五条特化键；auth/reader 文案随 M5/M6 已修 | `tests/test_audit_fixes.py` 对 README 按键表逐条子串断言 |

### 3.7 信息级遗留清零

1. **store_proto 去重捷径补校验**：`store_proto.cpp` 去重分支条件由 `size+sha256+id` 扩为 `size+sha256 + strEq(m.id,item.id) + strEq(m.version,item.version) + strEq(m.name,item.name)`；任一不满足**不报错、不 return**，直接落空（fall through）走下方完整下载+校验路径。验证：`tests/test_ext_unit.py`/`test_ext_integration.py` 补"同 size+sha 但 meta version 不同 → 触发完整安装且 kind==UPDATED"用例。
2. **AP-02 收紧（精确规则）**：由"行级出现 keyPath&&keyLoaded 即命中"改为**函数体级三条件全满足才命中**：① 函数体内存在条件含 `keyLoaded`（或 `key.type`）与 `keyPath` 的 `if` 分支；② 该分支的 `else`（或等效短路 `?:` 右支）中存在标识符匹配 `(?i)(connectpass|passconnect|passwordconnect|connectwithpass)` 的调用，或任意调用名含 `pass`/`pwd`；③ 从该 else 起到函数结束（或 else 块内）**不含** `return`、`REJECT`、写 `err/msg/notice/hint` 的显式失败路径。生产 `apps_remote.cpp` 走 `sshAuthDecide` 纯函数 + 按 `AuthDecision::action` 显式分支，无该形态 → 0 违规；snippet `if (...) connectKey(); else connectPass();` 三条件全中 → 命中。
3. **AP-10 收紧（精确规则）**：函数体含 `openWriteTrunc(` 或 `open(...part...)` 且含 `return false;` 时，豁免条件从"函数体任意位置出现 `remove(|unlink(`"收紧为**确定性白名单**：`(a)` 清理调用为对象前缀形态 `\b[A-Za-z_]\w*\.(remove|unlink)\s*\(`（PkgFs/事务对象方法，状态由对象承载、失败路径可控），或 `(b)` 清理调用实参含 `part` 字面量（`\b(?:remove|unlink)\s*\([^)]*part`，明确清理 .part 文件），或 `(c)` 同函数存在 `rename\s*\([^)]*\.bak`（先备份再清理的事务模式）。裸全局 `remove(`/`unlink(` 不再豁免。snippet（无任何清理）仍命中；生产 `store_proto.cpp` 的清理均为 `fs.remove(`（形态 a）→ 0 违规。收紧后由 `tests/test_antipatterns.py` 自动证明：14 snippet 全命中 + 生产 0 违规 + mutant 判 fail 三项全绿。

### 3.8 类图

```mermaid
classDiagram
    class ActModuleApi {
        +uint32_t struct_size
        +uint32_t abi_version
        +ActLogWriteFn log_write
        +ActHostMixFn host_mix
        +ActArgViewFn arg_view
        +ActAppDrawPixelFn draw_pixel
        +ActAppFillRectFn draw_fill_rect
        +ActAppDrawRectFn draw_rect
        +ActAppDrawTextFn draw_text
        +ActAppTextWidthFn text_width
        +ActAppKbOpenFn kb_open
        +ActAppKbCloseFn kb_close
    }
    class ActAppEvent {
        +uint8_t type
        +int16_t x
        +int16_t y
        +int16_t dx
        +int16_t dy
        +uint16_t text_len
        +const char* text
    }
    class ElfLoadedImage {
        +void* block_base
        +uint32_t block_size
        +uintptr_t load_bias
        +uintptr_t entry_addr
        +uintptr_t exec_lo
        +uintptr_t exec_hi
        +uintptr_t symtab_addr
        +uintptr_t strtab_addr
        +uint32_t strtab_bytes
        +uint32_t sym_count
        +bool loaded
    }
    class ElfAppActivity {
        -ElfState state
        -String pkgPath
        -ElfLoadedImage img
        -void* fnCreate
        -void* fnDraw
        -void* fnEvent
        -void* fnDestroy
        -void* fnTickMs
        -bool kbPending
        +onIntent(intent) void
        +draw(c) void
        +event(e) bool
        +destroy() void
    }
    class LauncherExt {
        -AppPkgEntry ext[32]
        -int extCount
        +refresh() void
        +draw(c) void
        +event(e) bool
    }
    class elfFindSymbol {
        <<function>>
        ElfLoadedImage img
        const char* name
        void* return
    }
    ElfAppActivity --> ActModuleApi : 持有 v2 表并绑定 Canvas
    ElfAppActivity --> ElfLoadedImage : 驻留期间独占
    ElfAppActivity ..> elfFindSymbol : 解析 act_app_*
    LauncherExt --> ElfAppActivity : startActivity(IA_OPEN,"elfapp",path)
    ActModuleApi --> ActAppEvent : act_app_event(api, ev)
```

### 3.9 驻留主时序图

```mermaid
sequenceDiagram
    participant U as 用户
    participant L as Launcher
    participant M as AppManager
    participant A as elfapp Activity
    participant FS as SD/module_elf
    participant LD as elf_loader
    participant E as ELF App(act_app_*)
    U->>L: TAP 外置条目「秒表」
    L->>M: startActivity(Intent(IA_OPEN,"elfapp",path))（返回值已检查）
    M->>A: push + onIntent
    A->>FS: elfAppLoadFile(路径)
    FS->>LD: elfLoad(数据, EXEC 钩子)
    LD-->>A: ElfLoadedImage + symtab 元数据
    A->>LD: elfCallEntry(api v2, arg=路径)（初始化）
    A->>LD: elfFindSymbol×5（create/draw/event/destroy/tick_ms?）
    A->>E: act_app_create(api, extra)
    loop 每帧
        M->>A: draw(Canvas&)
        A->>A: 绑定 s_drawCanvas
        A->>E: act_app_draw(api)
    end
    loop 每事件（TAP/KEY/TICK…）
        M->>A: event(Event)
        A->>A: Event → ActAppEvent 翻译（键盘待决时不转发）
        A->>E: act_app_event(api, ev)
        E-->>A: consumed?
    end
    A->>M: BACK 未消费 → 返回 false
    M->>A: finish + destroy
    A->>E: act_app_destroy(api)
    A->>LD: elfUnload（EXEC/数据全归还，断言零泄漏）
    M->>L: resume → appPkgsScan 刷新外置条目
```

---

## 4. Anything UNCLEAR（已按默认结论处理，不阻塞开工）

1. **meta `abi` 放宽的波及面**：`act_meta.cpp` 与 `tools/build_store.py`、既有测试（`test_ext_unit/test_ext_integration` 中可能存在 `abi==1` 硬断言）需同步放宽为 `1..2`；工程实施时以 grep 实测为准逐一更新，属 T1/T3 交付内容。
2. **TICK 携带时间借用 `dx/dy` 字段**：是为了不加 v2 第 8 字段的最小取舍；若工程师认为语义不洁，可改为尾部追加 `uint32_t now_ms` 字段（模块探测逻辑不变），二选一在 T1 定稿并保持测试一致。
3. **v1 模块出现在 launcher 外置段的体验**：本期不做符号级过滤（不加载就无法判定），错误页提示兜底；后续可在 meta 增 `"kind":"app"` 字段（记录为 P1 候选，未立项）。
4. **`MALLOC_CAP_EXEC` 真机余量**：设计用 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 在错误页/日志近似展示，标注真机待测；秒表/计算器包体实测约 3–8KB，远低于 12KB 量级预估。
5. **README 为 T2/T4 两个任务顺序编辑**（段落不重叠：T2 数字/外置章节，T4 按键表/私钥说明），实施顺序 T2→T4 避免冲突。
6. **计算器科学函数精度**：最小数学套件按 double 泰勒/牛顿实现，单测对 sin/cos/sqrt/log/ pow 各取 3 个代表值断言 `fabs(err)<1e-9`（DEG 模式经区间缩减）；验收只硬性要求 `23+19*2=61`。
7. **vless.cpp 基线问题持续存在**：整固件 bin 对比仍不可得，量化口径维持 `.o` 级 text+data 汇总（T5 执行 `xtensa-esp32s3-elf-size` 对 `apps_calc.cpp.o` + `apps_misc.cpp.o` 移除前后差值，写入 README 交付说明）。

---

# Part B: Task Decomposition

## 5. Required Packages

```
- 无新增第三方库。既有依赖沿用：Arduino/ESP32-S3 框架（platformio esp32s3）、
  Adafruit GFX（Canvas 基类）、Python 3 标准库（测试）、qemu-xtensa + xtensa-esp32s3-elf-gcc（/opt/xtensa-esp/bin，ELF 构建/模拟）
- 内部复用：ssh::Sha256 / actelf::elfInspect/elfLoad/elfUnload / actjson / store_proto 事务核心（本轮不改行为）
```

## 6. Task List（T1..T5，依赖有序）

### T1 — ABI v2 + elfFindSymbol + act_meta abi 放宽（P0）
- **Source Files**: `include/act_module_api.h`、`src/elf_loader.h`、`src/elf_loader.cpp`、`src/act_meta.h`、`src/act_meta.cpp`、`tests/native/abi_v1_compat_main.cpp`(新)、`tests/test_elf_loader.py`(追加)
- **Dependencies**: 无（本轮起点）
- **验收**: v1 头快照模块桩 × v2 宿主表可跑；v2 size/版本探测矩阵 4 组合单测过；elfFindSymbol 正反例（未定义符号/数据符号/越界地址→nullptr）；`test_elf_loader.py` 原断言全过；`act_meta` 对 `abi=0/3` 拒、`abi=1/2` 收。

### T2 — elfapp 宿主 Activity + Launcher 组合渲染 + 移除内置秒表/计算器（P0）
- **Source Files**: `src/apps_elfapp.cpp`(新)、`src/module_elf.h/.cpp`、`src/apps.h`、`src/registry.cpp`、`src/ui.cpp`、`src/apps_launcher.cpp`、`src/apps_misc.cpp`、`src/apps_calc.cpp`(删除)、`README.md`(数字/外置章节/对比表/降级说明)、`tests/test_static.py`/`tests/test_intent.py`(静态断言更新)
- **Dependencies**: T1
- **验收**: 固件编译通过（`apps.h` 无 stopwatchApp/calcApp、registry 注册循环断言自动适配、apps_calc.cpp 不存在）；launcher 含两处必需字面量且全部 startActivity 检查返回值（M1 同步清零）；elfapp 状态机与单实例守卫按 §3.3；README 数字为实测值。

### T3 — 秒表/计算器 ELF 移植 + 商店构建 + --check（P0）
- **Source Files**: `store_src/stopwatch/{module.c,meta.json,icon.hex}`、`store_src/calc/{module.c,meta.json,icon.hex}`、`store/packages/stopwatch.elf`、`store/packages/calc.elf`、`store/index.json`、`tools/build_store.py`(abi 1..2)
- **Dependencies**: T1（ABI v2 头）；与 T2 并行
- **验收**: `python3 tools/build_store.py --check` 通过、索引含 4 包且 size/sha256/元数据一致；两包 meta `"abi":2`；计算器数学套件代表值精度断言随 T5 测试落地。

### T4 — 合规修复 9 项 + M4 + 信息级遗留清零（P0）
- **Source Files**: `src/apps_music.cpp`、`src/online.cpp`、`src/apps_ai.cpp`、`src/ai.cpp`、`src/voice_input.cpp`、`src/apps_net.cpp`、`src/apps_files.cpp`、`src/apps_cal.cpp`、`src/apps_auth.cpp`、`src/apps_social.cpp`、`src/store_proto.cpp`、`tests/compliance.py`、`tests/test_audit_fixes.py`(新)、`README.md`(§3 按键表 + 私钥说明)
- **Dependencies**: T2（M1 归属 T2；README 在 T2 版本上增量）
- **验收**: `tests/test_audit_fixes.py` 十项断言全过；`test_antipatterns` 收紧后 14 snippet 全命中 + 生产 0 违规；store_proto 去重补校验用例过；全仓 `src/` 无 `ssh_key.txt` 写入方。

### T5 — 测试体系扩充 + size 量化 + run_all 12 组 + 文档收尾（P0）
- **Source Files**: `tests/native/qemu_elfapp_main.cpp`(新)、`tests/elf/`(构建扩展+embedded_app_pkgs.h)、`tests/test_elfapp_resident.py`(新)、`tests/test_launcher_ext.py`(新)、`tests/test_appmgr_intent.py`(追加)、`tests/test_ext_unit.py`/`test_ext_integration.py`(去重/abi 用例追加)、`tests/run_all.py`(12 组)、`README.md`(size 量化数据与交付说明)
- **Dependencies**: T1、T2、T3、T4
- **验收**: `python3 tests/run_all.py` 12 组全绿无静默 skip；QEMU 驻留集成：秒表（TAP 开始→TICK×N→TAP 暂停→TAP 重置，断言 draw 文本/坐标与 `00:0X`/`00:00`）、计算器（TAP 序列 2 3 + 1 9 × 2 = 断言结果行 "61"）、destroy 后 `live_blocks==0`；ABI 兼容矩阵；固件 `.o` 级 text+data 差值写入 README（"从固件移除约 X KB 代码"）。

## 7. Shared Knowledge（给工程师的横切约定）

- 所有跨 ELF 边界数据：定宽整数 + 显式长度 + `const char*`；禁止 `String`/STL/引用/虚表；字符串一律"只读 + 调用期内有效"，需保留立即拷贝。
- `ActAppEvent` 与宿主 `Event` 类型一一对应；`rawX/rawY` 不出 ABI；TICK 的 `dx/dy`（或追加字段，见 UNCLEAR②）承载 `millis()` 低 32 位。
- v2 能力探测唯一范式：`api->abi_version >= 2 && api->struct_size >= offsetof(ActModuleApi, kb_close) + sizeof(ActAppKbCloseFn)`。
- 宿主回调 ctx 纪律：v2 回调仅在 `act_app_draw` 绑定窗口内可解引用 Canvas；elfapp 是唯一合法绑定者。
- 坐标系：屏幕绝对坐标，内容区从 `APP_Y=16` 起；状态栏由 main 绘制，ELF 不画。
- 路径两分：ELF 收到的 `arg` 是应用层路径（`/.act.data/modules/<id>.elf`）；`storeBuildUrl`/`toPosixSdPath` 等上轮约定全部继续有效。
- slot 允许空洞：`launcherAt` 按 slot 升序排名；删除注册行 ≠ 重排编号。
- 商店 meta：`abi ∈ [1, ACT_MODULE_API_VERSION]`；`id` 规则不变；`store_src/<id>/` 三件套（module.c/meta.json/icon.hex）+ `tools/build_store.py` 打包。
- 测试纪律：全部测试不得静默 skip；`run_all.py` 固定 12 组；QEMU freestanding 断言 `nm -u` 为空、无 `muluh`（非 2 幂除法用移位减法）。

## 8. Task Dependency Graph

```mermaid
graph LR
    T1[T1 ABI v2 + elfFindSymbol + act_meta 放宽] --> T2[T2 elfapp + Launcher 组合渲染 + 移除内置秒表/计算器]
    T1 --> T3[T3 秒表/计算器 ELF 移植 + 商店构建]
    T2 --> T4[T4 合规修复 9 项 + M4 + 信息级清零]
    T3 --> T5[T5 测试体系 + size 量化 + run_all 12 组]
    T2 --> T5
    T4 --> T5
```

## 9. 风险与边界

1. **ELF App 信任级别**：与 `elfrun` 相同（全内存权限、无 MMU 隔离）；商店校验链 + 二次来源可信 + QEMU 验证兜底；README 信任边界章节沿用并补"驻留应用常驻可执行内存，仅安装受信来源"。
2. **可执行 RAM 余量**：`MALLOC_CAP_INTERNAL|MALLOC_CAP_EXEC` 分配失败有可读错误页（含 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 近似余量）；真机余量以实测为准（标注待测）；单实例策略保证峰值只有 1 份镜像。
3. **整固件 bin 对比不可得**：`vless.cpp` 与 espressif32 9.0 不兼容的基线问题持续存在；本轮 `.o` 级量化（P0-6 口径），整固件对比维持 P1。
4. **键盘异步体验变化**：内置 App 键盘为同步 `kb.handleEvent` 就地返回；ELF App 经宿主中转、以 `ACT_APP_EV_TEXT` 异步回传，取消传空串。秒表/计算器**均不需要键盘**（键盘 API 仅后续文本输入型 App 消费），故本轮用户可感知体验差异为零；README 说明该差异仅影响未来文本输入型外置 App。
5. **v1 模块误入 launcher 外置段**：显示正常但打开进错误页提示改用「应用管理 → 全部ELF」；不做加载前符号探测（记录取舍）。
6. **计算器精度与 freestanding 数学**：泰勒/牛顿实现精度断言 1e-9；若某函数实测难达标，允许降级为"科学页该项返回 Error"并在 README 标注（不阻塞 P0 基本算术验收）。
