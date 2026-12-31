# ELF 执行器 + Xtensa 模拟器验证 — 增量系统架构设计

- 作者：高见远（Gao，架构师）
- 上游输入：`docs/prd-elf-loader.md`（许清楚）+ 主理人实测铁证（工具链、QEMU、ELF 段/重定位、syscall、windowed ABI）
- 目标仓库：`/workspace/activitized-esp32`
- 交付对象：工程师寇豆码按 T1..T5 直接实现；本文只做架构设计，不含业务代码改动
- 核心结论：**放弃 Unicorn，统一用 `qemu-xtensa`（linux-user）执行真实 Xtensa 机器码；加载核心 `src/elf_loader.cpp` 本身用 `xtensa-esp32s3-elf-g++` 交叉编译成 Xtensa，在 QEMU 里直接运行加载逻辑与测试 ELF，而不是在 x86 上重写模拟加载器。**

---

# Part A：系统设计

## 1. 实现方案与技术选型

### 1.1 核心难点与设计对策

| 难点 | 实测证据 / 根因 | 架构对策 |
| --- | --- | --- |
| 乐鑫 `ld.bfd` 对未定义外部函数生成 PLT 时触发断言 `elf32-xtensa.c:3920` | `-shared` 模块直接调用外部函数链接崩溃 | **模块 0 外部函数依赖**：宿主能力全部放进入口参数 `const ActModuleApi*` 函数指针表，模块内 `api->fn(...)` 间接调用（实测生成 `l32i.n` + `callx8`） |
| 入口符号被 `--gc-sections` 回收 | 未加默认可见性时曾出现空 `.text` | 入口固定 `act_module_entry`，用 `__attribute__((visibility("default")))` + `extern "C"`；链接参数固定 `-Wl,--export-dynamic -Wl,-e,act_module_entry` |
| `R_XTENSA_RELATIVE` 加数在内存原值而非 `r_addend` | 实测 `r_addend=0`，目标初值 `*P=0x16c` | 公式死定为 `*P = load_bias + *P`（32 位模运算）；`r_addend != 0` 或 `sym_idx != 0` 拒绝，避免歧义 |
| 重定位双重来源导致加两次基址 | 同一 `.rela.dyn` 既在 `PT_DYNAMIC` 又在 `SHT_RELA` | **只用 `PT_DYNAMIC` 的 `DT_RELA`/`DT_RELASZ` 作为唯一权威来源**；section header 表只做整体边界检查，绝不从中取重定位表 |
| 字面量池重定位落在 RX 段而非 `PF_W` 段 | 实测 `r_offset=0x144/0x160` 在 `.text` 前的 literal 池（RX `PT_LOAD`） | 重定位目标校验为“落在某个已映射 `PT_LOAD` 的 `p_memsz` 范围内且 4 字节对齐”，**不强制 `PF_W`**（P0 映射块执行前整体可写，重定位后才做 `prepare_exec`） |
| Xtensa 对非对齐 32 位访问触发 `LoadStoreError` | `l32i` 要求 4 字节对齐；文件缓冲偏移不保证对齐 | 磁盘结构体 `__attribute__((packed))` 仅用于 `sizeof` 布局断言；解析时用 **`memcpy` 到对齐的本地非 packed 变量** 或逐字节 LE 拼装；写运行时内存前保证 4 字节对齐并用对齐 32 位写 |
| `qemu-xtensa` brk 堆页默认不可执行 | 直接跳入 brk 内存触发 SIGSEGV `si_code=2` | 分配后调用 `mprotect(addr, len, 7)`（RWX）；guard 页用 `mprotect(..., 0)`（PROT_NONE）；syscall 封装在独立 `.S` 且 `entry`/`retw.n` 配对 |
| Xtensa windowed ABI 换栈风险 | `call8/entry` 旋转窗口寄存器，window overflow/underflow 依赖栈帧 linkage 链 | **P0 不手工改写 `a1` 换独立栈**：复用已实测通过“宿主普通 C 函数直接 `callx8` 模块、窗口正确恢复”的当前栈调用，加调用前栈余量门禁（详见 3.7 与第 11 节） |
| QEMU linux-user 无 Unicorn 式逐指令内存 hook/指令计数器 | 已实测选定 `qemu-xtensa` | 死循环用 Python `subprocess.run(timeout=...)` 墙钟预算强杀并映射逻辑错误标签；越界访问/跳飞靠 `PROT_NONE` guard 页与未映射地址触发 SIGSEGV，由独立子进程非零/信号退出码判定；正向用 `-d in_asm,nochain` 证明 PC 在模块可执行段内执行 |

### 1.2 技术选型与理由

1. **模块形态：`ET_DYN`（`e_type=3`）+ `EM_XTENSA`（`94`）+ 小端 ELF32**。加载器按跨度分配一次连续可执行内存块，`load_bias` 用无符号模运算，天然支持位置无关代码（PIC）。P0 **不支持 `ET_EXEC`**（避免固定虚拟地址冲突，返回 `ERR_ELF_TYPE`；PRD 7.1 亦将 `ET_DYN` 定为默认）。
2. **加载核心纯 C++17、零 Arduino 依赖**：`src/elf_loader.h` / `src/elf_loader.cpp` 只用 `<stdint.h>`、`<stddef.h>` 与自有定长缓冲操作，不使用 `String`、`SD_MMC`、`malloc` 全局隐式依赖或 `snprintf`。分配、释放、可执行准备/缓存同步、栈余量查询全部通过回调注入，因此**同一份 `.cpp` 同时编进固件和 Xtensa QEMU harness**。
3. **入口定位：`.dynsym` 按名查找 `act_module_entry`，不 fallback `e_entry` 替代符号**。通过 `PT_DYNAMIC` 的 `DT_SYMTAB`/`DT_STRTAB`/`DT_STRSZ`/`DT_SYMENT`（配合 `DT_HASH` 的 `nchain` 或相邻节区推算符号数）遍历动态符号表，避免依赖 section header。PRD 3.3 P0.3 要求“未找到 `act_module_entry` 返回明确错误”，所以 P0 **关闭 `e_entry` 名字缺失时的回退**；`e_entry` 仅做一致性边界校验（若非零须落在可执行文件支撑区）。
4. **模拟器：QEMU 8.2.2 `qemu-xtensa`（linux-user）**。明确不使用 PyPI `unicorn 2.1.4`（无 Xtensa），也不尝试编译 Unicorn Xtensa 分支。`qemu-xtensa` 直接执行 ESP32-S3 工具链产出的 windowed ABI 指令与 `retw.n`，宿主 harness 与模块互调窗口恢复已实测成功。
5. **UI/生命周期：一次性函数调用（run-to-completion）+ 独立内置确认页 Activity**。模块不注册进 `AppRegistry`（现有 `registry.h` 只有 `add` 没有 `remove`，`AppManager::pop()` 不解除注册）；确认页 `elfRunnerApp` 是常驻固件内置 Activity（`launcher=false`），只临时加载模块代码块并在返回后立即卸载释放，天然绕开驻留模块的注册表生命周期陷阱。

### 1.3 与 PRD 的明确裁决（实现前必须知悉）

| PRD 条目 | 本文裁决 | 理由与诚实说明 |
| --- | --- | --- |
| PRD 3.3 P0.4 / 4.5：Unicorn 源码版或 QEMU；10,000,000 条指令预算、内存 hook | **固定 QEMU `linux-user`**；预算用 **Python 墙钟超时（默认 3.0s，硬上限 <10s）** 实现；内存拦截用 **PROT_NONE guard 页 + 未映射地址 SIGSEGV** | 主理人已实测定死 QEMU，Unicorn 2.1.4 无 Xtensa。QEMU linux-user 不向普通 guest C 程序暴露精确退休指令数或单步内存 hook。测试输出与报告必须写 `budget_mode=wall_clock`，**不得宣称精确指令数预算或进程内 hook 恢复** |
| PRD 3.3 P0.3：独立 16KB 内部栈 | **P0 复用调用者当前栈 + 栈余量门禁 + 栈金丝雀检查；独立切栈列 P1** | 实测已证明当前栈 windowed ABI 调用/回调完全正确；无完整窗口 linkage 链的手工 SP 切换在多层调用下存在 window overflow 触发 SIGILL 风险。固件主循环栈已由 `platformio.ini` 配为 24576B，运行前检查剩余栈水位 ≥ `min_stack_free_bytes`（默认 12KB） |
| PRD 3.3 P0.1：`ET_EXEC` 可选 | P0 仅 `ET_DYN` | 简化映射与安全防护；`ET_EXEC` 返回 `ERR_ELF_TYPE` |
| PRD 3.3 P0.2：预期含 `R_XTENSA_32` | P0 白名单仅 **`R_XTENSA_NONE(0)`、`R_XTENSA_GLOB_DAT(3)`、`R_XTENSA_RELATIVE(5)`** | PRD 7.6 明确“不预先写死超出实测的类型表，以 readelf 确认最小必需集”。固定预设实测产生 type 5；显式导出数据符号经 GOT 实测产生 type 3。type 1/4/6/20+ 一律 `ERR_UNSUPPORTED_RELOC`，不猜 Xtensa 特殊原地加数语义 |
| PRD P1：扫描/设置/文件管理整合 | **纳入本期实现（T4 扫描只展示，T5 显式确认后运行）**，但不改 `.bin` 校验契约、不自动执行 | 用户明确要求固件扫描/文件管理分流与 `module.h` 注释同步，控制范围在只读展示 + 显式确认一次性运行 |

### 1.4 既有静态测试约束与兼容方案（已实读源码核实）

**`tests/test_intent.py::test_module_abi`（第 144–151 行）真实断言**只有：

```python
assert "ACT_MODULE_MAGIC" in mh and "ACT_MODULE_ABI" in mh
assert "ACT_MODULE_MAGIC" in mc and "crc32" in mc.lower()
assert "0xEDB88320U" in mc
assert (zlib.crc32(b"123456789") & 0xFFFFFFFF) == 0xCBF43926
assert "modulesScan()" in src("main.cpp")
```

- 它**没有**断言 `"kind=1 不执行"` 或任何注释字面字符串。因此**不需要修改 `tests/test_intent.py`**。
- 保持 `module.h` 的 `ACT_MODULE_MAGIC`、`ACT_MODULE_ABI`、`moduleVerify()` 原逻辑不动；`module.cpp` 继续包含 `ACT_MODULE_MAGIC`、`crc32`（小写匹配）与 `0xEDB88320U`；`main.cpp` 的 `modulesScan();` 不动。
- `module.h` 注释同步为真实能力：`.bin kind=1` 仍是“原生清单，仅校验与展示、不按 `.bin` 执行”；新增**独立裸 ELF32 `.elf` 原生模块**经 ELF 加载器校验与一次性执行。

其他必须守住的静态断言：

| 测试 | 断言点 | 本设计规避方式 |
| --- | --- | --- |
| `test_intent.py::test_registry_and_launcher_decoupled` | `apps.h` 每个 `extern const App X;` 都在 `registry.cpp` 出现 `&X`；Launcher 不硬编码 `&musicApp/&filesApp` | `apps.h` 加 `extern const App elfRunnerApp;` 同时 `registry.cpp` 加 `&elfRunnerApp`，`launcher=false`；`apps_launcher.cpp` 不改 |
| `test_intent.py::test_no_global_coupling` | 禁全局符号在所有 `src/*.cpp/.h`（含注释）不得出现；`apps_files.cpp` 保留 `filesOnIntent`；`apps_net.cpp` 保留 `setOnResult` | 不引入禁用标识符；分流只加局部 `isElf()` 判断，不新增跨 App 全局变量，路径走 `Intent.data` |
| `test_intent.py::test_ota_partitions` | `apps_net.cpp` 含 `"SD 卡升级固件"`、`platformio.ini` 含分区配置、`ota.cpp` 符号 | `kSetItems` 只在尾部追加 `"原生模块"`（`kSetCount` 14→15），原 14 项文本与索引 0..13 完全不变；`platformio.ini`、`ota.cpp` 不改 |
| `test_static.py::test_icon_enum` | `IC_COUNT == 42` 顺序与 `gen_icons.py` 一致 | 不改 `ui.h`；ELF 默认图标直接用现有 `IC_BOLT`（已确认在枚举内） |
| `test_static.py::test_brace_balance` | 剥离注释和字符串后统计 `{}`/`()`/`[]` 数量相等 | 新 `src/*.cpp/.h` 中避免使用 `'{`/`'}'` 单字符字面量与多余不平衡括号注释 |
| `test_static.py::test_ui_bounds` | 常量参数 `fillRect/uiOutlined/uiCard/CBox` 在 200×200 内且卡片 `>=40x20` | `elf_runner.cpp` 使用固定常量且满足尺寸约束的控件参数，或走 `txtDraw`/`uiPageHeader` |
| `test_static.py::test_compile_error_guard` | 无多字符转义常量 `'\\r\\n'`、无 `server.available()` | 代码遵守 |
| `test_static.py::test_cstr_arg_guard` | `.kb.open` 前两参必须 `.c_str()` 或字面量 | `elf_runner.cpp` 不使用软键盘 |
| 基线结果 | 当前实测 `python3 tests/run_all.py` = **8/8 通过** | 新增第 9 组 `"Xtensa ELF 加载模拟"` 追加到 `TESTS` 末尾，原 8 组元组不动，目标 **9/9** |

---

## 2. 文件列表与相对路径

### 2.1 新增生产源文件（共 7 个，`src/` 下仅 6 个，满足 ≤8 约束）

| 路径 | 类型 | 任务 | 职责 |
| --- | --- | --- | --- |
| `include/act_module_api.h` | 新增 | T1 | 模块开发公共纯 C ABI 头：`ACT_MODULE_API_VERSION`、`ActModuleApi`、入口 typedef、可见性宏；无 C++/Arduino 依赖 |
| `src/elf_format.h` | 新增 | T2 | 最小 ELF32 常量、枚举值、packed 磁盘结构体（仅布局断言）与对齐本地视图结构体、ELF32 `r_info` 宏 |
| `src/elf_loader.h` | 新增 | T2 | 纯 C++17 核心公开接口：错误码、限制、回调 hooks、导出符号表、加载句柄、结果与 inspect/load/call/unload/run 函数声明 |
| `src/elf_loader.cpp` | 新增 | T2 | 纯 C++17 核心实现：严格校验、跨度计算、PT_LOAD 映射/BSS 清零、PT_DYNAMIC 解析、白名单重定位、`.dynsym` 入口与显式导出表解析、一次性调用封装与全路径释放；不用 `String`/`snprintf`/异常/RTTI |
| `src/module_elf.h` | 新增 | T4 | Arduino 固件外壳接口：`elfModuleInspectFile`、`elfModuleRunFile`、`ElfModuleRunSummary`（含 `String` 摘要/日志）、`MALLOC_CAP_EXEC` 分配与 cache 适配 |
| `src/module_elf.cpp` | 新增 | T4 | 固件平台适配实现：SD 读文件、路径前缀归一化、`heap_caps_malloc(MALLOC_CAP_INTERNAL \| MALLOC_CAP_EXEC)`、cache 同步、`ActModuleApi` 宿主回调（限长日志、`host_mix`、参数视图）、重入保护、完整释放 |
| `src/elf_runner.cpp` | 新增 | T5 | 内置一次性确认/运行页 Activity `elfRunnerApp`：空 `data` 列 ELF 列表、有 `data` 显示详情与校验状态、二次确认后运行、展示退出码/错误/日志摘要、BACK 回传 `IntentResult` |

### 2.2 修改的既有生产文件（6 个，改动最小化）

| 路径 | 任务 | 改动内容 |
| --- | --- | --- |
| `src/module.h` | T4 | 更新顶部能力注释与 `kind` 字段注释（区分 `.bin kind=1` 清单与 `.elf` 可执行模块）；`ActModuleInfo` **尾部追加** `uint8_t format; uint8_t verified; uint16_t reserved2; uint32_t fileSize; char note[48];`，新增格式常量宏；原 `hdr`、`path` 字段顺序与 `ActModuleHeader` 布局完全不变 |
| `src/module.cpp` | T4 | `modulesScan()` 在原 `.bin` 分支之外增加 `.elf` 分支：POSIX 扫描 `/sdcard/.act.data/modules` 逻辑保留，`.elf` 记录路径（建议统一存应用层 `/.act.data/modules/<name>` 供 `SD_MMC` 使用，或存 POSIX 路径由外壳归一化），调 `elfModuleInspectFile` 填 `verified/note/fileSize`，`hdr` 清零，绝不伪造 ACTM 头/CRC，绝不执行；原 `moduleVerify` 一行不改 |
| `src/apps.h` | T5 | 尾部增加 `extern const App elfRunnerApp;` |
| `src/registry.cpp` | T5 | `AppRegistry::init()` 末尾增加 `add({"elfrun", "原生模块", &elfRunnerApp, IC_BOLT, 24, false, false});`（已含 `ui.h`） |
| `src/apps_files.cpp` | T5 | 增加 `isElf(name)`（小写后 `endsWith(".elf")`）；`filesSendIntent` 首分支：`.elf` -> `mgr.startActivity(Intent(IA_OPEN, "elfrun", full))`；`filesRunAction` `idx==0` 对 `.elf` 走 `filesSendIntent`；`filesOnIntent` 收到外部 `IA_EDIT` 且 `.elf` 时转发 `"elfrun"` 而不进文本编辑器。`.mp3` 与普通文本原分支不变 |
| `src/apps_net.cpp` | T5 | `kSetCount` 改 15，`kSetItems` 末尾追加 `"原生模块"`，`setActivate` 增加 `case 14`：启动 `Intent(IA_OPEN, "elfrun")`（`data` 为空 -> 列表模式）；底部 `"模块%d"` 计数与 `"SD 卡升级固件"` 文本保持不变 |

**明确不改**：`platformio.ini`（PlatformIO 自动编译 `src/` 下 `.cpp`，自动包含 `src/` 与 `include/`；已有 `-std=gnu++17`）、`src/intent.h`（直接复用 `IA_OPEN` + `target="elfrun"` + `data=路径`，无需新增枚举值）、`src/registry.h`、`src/app.h`、`src/ota.cpp`/`ota.h`、`src/main.cpp`、`src/ui.h`。

### 2.3 测试、示例与构建脚本文件

| 路径 | 类型 | 任务 | 说明 |
| --- | --- | --- | --- |
| `tests/elf/toolchain.py` | 新增 | T1 | 工具链/QEMU 路径探测（支持环境变量覆盖）、固定编译/strip 参数常量、`run_cmd` 封装 |
| `examples/elf_module/hello.c` | 新增 | T1 | 最小用户示例模块（`ACT_MODULE_ENTRY` 入口 + `log_write`/`host_mix`） |
| `examples/elf_module/build.sh` | 新增 | T1 | 模块开发一键编译/strip 脚本（环境变量覆盖 + 三处回退探测 + 参数固化） |
| `tests/elf/xtensa_runtime.S` | 新增 | T3 | `_start` 启动入口 + `act_sys_write`/`act_sys_exit`/`act_sys_brk`/`act_sys_mprotect` syscall 包装（windowed ABI 对齐） |
| `tests/elf/harness_main.cpp` | 新增 | T3 | Xtensa harness：freestanding `memcpy/memset/memmove/memcmp`、基于 `brk`+`mprotect` 的 guard/canary 跟踪分配器、宿主 `ActModuleApi`、读取嵌入测试用例表并执行 `elfLoad`/`elfCallEntry`/`elfRun`，支持 `list`/单用例/`all` 模式与标准输出协议 |
| `tests/elf/modules/mod_basic.c` | 新增 | T3 | 正向：返回常量 `0x12345678` |
| `tests/elf/modules/mod_globals.c` | 新增 | T3 | 正向：`.data` 初值 + `.bss` 清零 + 写读；供跨次重载恢复初值测试 |
| `tests/elf/modules/mod_host_api.cpp` | 新增 | T3 | 正向：C++ `extern "C"` 模块调用 `log_write`、`host_mix`、`arg_view` |
| `tests/elf/modules/mod_export_data.c` | 新增 | T3 | 正向：`extern uint32_t act_host_counter;` 触发 `R_XTENSA_GLOB_DAT`，从显式导出表解析 |
| `tests/elf/modules/mod_unexported.c` | 新增 | T3 | 负例源：引用未导出的 `missing_export_xyz` 数据符号 |
| `tests/elf/modules/mod_spin.c` | 新增 | T3 | 死循环模块（测墙钟预算拦截） |
| `tests/elf/modules/mod_oob.c` | 新增 | T3 | 写未映射高地址 `0x7fff0000`（测 SIGSEGV 拦截） |
| `tests/test_elf_loader.py` | 新增 | T3 | Python 驱动：编译 harness 与模块、strip、ELF 变异生成负例、生成 `cases_blob.h`、逐用例独立 `qemu-xtensa` 进程断言、`-d in_asm,nochain` PC 证据、sha256/版本日志、超时与故障隔离测试；对外暴露 `test_elf_loader()` |
| `tests/run_all.py` | 修改 | T3 | 仅 `import test_elf_loader` 并在 `TESTS` 末尾追加 `("Xtensa ELF 加载模拟", test_elf_loader.test_elf_loader)` |

**构建产物目录**：全部写入 `<repo>/.pio/elf-tests/`（`.elf`、strip 后模块、`cases_blob.h`、链接出的 `harness`、QEMU trace 日志）。`.gitignore` 已忽略 `.pio/`，**不污染 git 工作区，也无需改 `.gitignore`**。测试结束保留产物便于 `addr2line`/`readelf` 排查。

---

## 3. 核心数据结构与接口契约

### 3.1 模块构建与公共 C ABI（`include/act_module_api.h`）

**固定模块编译预设**（写入 `tests/elf/toolchain.py` 与 `examples/elf_module/build.sh`，不得散落修改）：

```bash
# C 模块
xtensa-esp32s3-elf-gcc  $CFLAGS_COMMON -c mod.c -o mod.o
# C++ 模块追加：-fno-exceptions -fno-rtti -fno-use-cxa-atexit
CFLAGS_COMMON="-nostdlib -nostartfiles -fno-builtin -fno-stack-protector -O2 \
  -fdata-sections -ffunction-sections -fPIC"
LDFLAGS_MOD="-shared -nostdlib -nostartfiles -Wl,--gc-sections \
  -Wl,-e,act_module_entry -Wl,--export-dynamic"
# 链接：${CXX_OR_CC} $(LDFLAGS_MOD) objs... -o mod.elf -lgcc
# 说明：固定模块内函数间接调用 api 表，不会产生 PLT；补 -lgcc 仅为编译器运行时保险。
```

- **严禁模块引用未定义外部函数符号**（会触发 `ld.bfd` PLT 断言）；严禁依赖 C++ 全局构造函数/析构函数（`.init_array` 非空直接拒绝）。
- strip 预设：`xtensa-esp32s3-elf-strip --strip-debug --remove-section=.comment --remove-section=.xt.lit --remove-section=.xt.prop module.elf`。构建脚本 strip 后自动断言 ELF 头仍是 `ELF32/LSB/EM_XTENSA/ET_DYN`，且动态段含 `DT_SYMTAB/DT_STRTAB/DT_RELA`；**绝不使用会误删动态符号/重定位段的参数**。不指定自定义链接地址（P0 用工具链默认 `-shared` 布局，实测 `PT_LOAD` 同余对齐正常）。
- ABI 参数 `windowed`（默认），不开 `-mabi=call0`、不加 `-mlongcalls`（模块与宿主同工具链编译，间接指针调用不受短距 `call8` 限制；`call8` 仅用于模块内部近距离调用，PIC 下由链接器处理）。入口参数签名固定：

```c
/* include/act_module_api.h */
#ifndef ACT_MODULE_API_H
#define ACT_MODULE_API_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_MODULE_API_VERSION 1u

typedef struct ActModuleApi ActModuleApi;

/* 纯 C ABI：定宽整数 + 显式长度，禁止跨边界传 String/std::vector/Canvas&。 */
typedef int32_t (*ActModuleEntryFn)(const ActModuleApi* api,
                                    const char* arg,
                                    uint32_t arg_len);

typedef void (*ActLogWriteFn)(const uint8_t* data, uint32_t len);
typedef uint32_t (*ActHostMixFn)(uint32_t a, uint32_t b);
typedef const uint8_t* (*ActArgViewFn)(uint32_t* out_len);

struct ActModuleApi {
  /* 首两字段固定：结构体字节数 + ABI 版本。只追加字段，不改顺序/类型。 */
  uint32_t struct_size;
  uint32_t abi_version;

  /* 追加有长度上限的宿主日志；data 不要求 NUL 结尾，len 超长部分由宿主安全截断。 */
  ActLogWriteFn log_write;

  /* 可验证返回值的宿主计算：uint32_t 模运算 (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U)。 */
  ActHostMixFn host_mix;

  /* 返回当前调用 arg 的只读视图并写出长度（arg_len==0 时可返回 NULL，*out_len=0）。
   * 指针仅在本次入口调用期间有效，模块不得保存到卸载后使用。 */
  ActArgViewFn arg_view;

  /* P1 追加 draw_pixel 等字段的位置：必须放尾部，并用 struct_size 判定是否存在。 */
};

#define ACT_MODULE_ENTRY \
  __attribute__((visibility("default")))

/* C++ 模块写法：
 * extern "C" ACT_MODULE_ENTRY int32_t act_module_entry(
 *     const ActModuleApi* api, const char* arg, uint32_t arg_len);
 * C 模块写法（头文件宏不能自带 extern "C"，避免 C 编译失败）：
 * ACT_MODULE_ENTRY int32_t act_module_entry(...);
 */

#ifdef __cplusplus
}
#endif
#endif
```

> 注意：为了让 C 与 C++ 都能 `#include`，`ACT_MODULE_ENTRY` 只含 `visibility` 属性；C++ 模块显式写 `extern "C"`（示例和 `mod_host_api.cpp` 示范）。或者定义 `ACT_MODULE_EXPORT_C` 在 C++ 下展开 `extern "C"`，二选一并写进头文件注释，本文采用前一种最直观方式。

**ABI 版本兼容规则**：

1. 模块侧使用 `api` 前先判断 `api != NULL && api->abi_version >= ACT_MODULE_API_VERSION && api->struct_size >= 预期字节数`；调用 P1 追加字段时检查对应 `offsetof + sizeof(字段)` 不超过 `struct_size`。
2. 固件与 harness 填表时 `struct_size = sizeof(ActModuleApi)`，`abi_version = ACT_MODULE_API_VERSION`。在 32 位 Xtensa 上 5 个 32 位字段 = **20 字节**（用 `static_assert(sizeof(ActModuleApi) == 20, ...)` 仅在 `__xtensa__` 下断言，x86 编译不触发）。
3. 加载器在调用入口前校验 `api != nullptr`、`api->abi_version >= 1`、`api->struct_size >= sizeof(ActModuleApi)`，并拒绝重入（固件外壳 `static bool s_running` 守卫，返回 `ERR_BUSY`）。
4. 宿主回调上下文为 P0 单次同步执行的非重入静态上下文（日志缓冲、当前 arg 指针），因此回调不需要额外 `void* user` 参数，签名与 PRD 的 `log_write(ptr,len)`/`host_mix(u32,u32)` 对齐。

### 3.2 自定义最小 ELF32 格式头与非对齐防护（`src/elf_format.h`）

不依赖工具链 `<elf.h>`（newlib 头里缺少 `R_XTENSA_*` 和 Xtensa 私有动态 tag 定义，实测已核实），全部自定义常量：

```cpp
#pragma once
#include <stdint.h>

namespace actelf {
namespace wire {

static constexpr uint16_t ET_DYN = 3;
static constexpr uint16_t EM_XTENSA = 94;
static constexpr uint8_t ELFCLASS32 = 1;
static constexpr uint8_t ELFDATA2LSB = 1;
static constexpr uint8_t EV_CURRENT = 1;

static constexpr uint32_t PT_LOAD = 1;
static constexpr uint32_t PT_DYNAMIC = 2;
static constexpr uint32_t PT_INTERP = 3;
static constexpr uint32_t PF_X = 1;
static constexpr uint32_t PF_W = 2;
static constexpr uint32_t PF_R = 4;

static constexpr uint16_t SHN_UNDEF = 0;
static constexpr uint8_t STB_WEAK = 2;
static constexpr uint8_t STT_NOTYPE = 0;
static constexpr uint8_t STT_FUNC = 2;

static constexpr int32_t DT_NULL = 0;
static constexpr int32_t DT_NEEDED = 1;
static constexpr int32_t DT_PLTRELSZ = 2;
static constexpr int32_t DT_PLTGOT = 3;
static constexpr int32_t DT_HASH = 4;
static constexpr int32_t DT_STRTAB = 5;
static constexpr int32_t DT_SYMTAB = 6;
static constexpr int32_t DT_RELA = 7;
static constexpr int32_t DT_RELASZ = 8;
static constexpr int32_t DT_RELAENT = 9;
static constexpr int32_t DT_STRSZ = 10;
static constexpr int32_t DT_SYMENT = 11;
static constexpr int32_t DT_REL = 17;
static constexpr int32_t DT_RELSZ = 18;
static constexpr int32_t DT_PLTREL = 20;
static constexpr int32_t DT_JMPREL = 23;
static constexpr int32_t DT_INIT_ARRAY = 25;
static constexpr int32_t DT_INIT_ARRAYSZ = 27;
static constexpr int32_t DT_FINI_ARRAY = 26;
static constexpr int32_t DT_FINI_ARRAYSZ = 28;
static constexpr int32_t DT_RELACOUNT = 0x6ffffff9;
static constexpr int32_t DT_XTENSA_GOT_LOC_OFF = 0x70000000;  // 乐鑫链接器实测产出
static constexpr int32_t DT_XTENSA_GOT_LOC_SZ  = 0x70000001;

static constexpr uint32_t R_XTENSA_NONE = 0;
static constexpr uint32_t R_XTENSA_32 = 1;         // 仅常量记录，P0 不支持
static constexpr uint32_t R_XTENSA_GLOB_DAT = 3;
static constexpr uint32_t R_XTENSA_RELATIVE = 5;

/* packed 只描述磁盘字节布局，禁止通过未对齐指针直接解引用其字段！ */
struct __attribute__((packed)) EhdrDisk {
  uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff;
  uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct __attribute__((packed)) PhdrDisk {
  uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
struct __attribute__((packed)) ShdrDisk {
  uint32_t name, type, flags, addr, offset, size, link, info, addralign, entsize;
};
struct __attribute__((packed)) SymDisk {
  uint32_t name, value, size; uint8_t info, other; uint16_t shndx;
};
struct __attribute__((packed)) RelaDisk { uint32_t offset, info; int32_t addend; };
struct __attribute__((packed)) DynDisk { int32_t tag; uint32_t val; };

static_assert(sizeof(EhdrDisk) == 52 && sizeof(PhdrDisk) == 32 &&
              sizeof(ShdrDisk) == 40 && sizeof(SymDisk) == 16 &&
              sizeof(RelaDisk) == 12 && sizeof(DynDisk) == 8, "ELF32 layout");

static inline uint32_t r_sym(uint32_t info) { return info >> 8; }
static inline uint32_t r_type(uint32_t info) { return info & 0xffu; }

}  // namespace wire
}  // namespace actelf
```

**非对齐访问强制规范（Xtensa `LoadStoreError` 防线）**：

1. 所有外部输入偏移 `e_phoff`、`p_offset`、`DT_*` 换算出的文件偏移，先用无符号溢出检查确认在 `[0, file_size]` 内，再读取。
2. 16/32 位整数一律用 `read_le16(const uint8_t*)` / `read_le32(const uint8_t*)`（逐字节拼装 `p[0] | (p[1]<<8) ...`，纯值计算不触发非对齐 `l32i`），或先把整结构体 `memcpy` 到**对齐的本地非 packed 副本**（如 `Phdr ph; memcpy(&ph, data+off, 32);`）再读字段。
3. **禁止写法**：`auto* ph = reinterpret_cast<const PhdrDisk*>(file_bytes + phoff); uint32_t x = ph->p_vaddr;`——即使 `PhdrDisk` packed，部分编译器优化或后续重构仍可能生成非对齐字加载。
4. 运行时重定位写地址 `P` 必须验证 `(addr & 3) == 0`，并使用对齐 `uint32_t` 访问（或封装 `write_u32_aligned(uint8_t* p, uint32_t v)`，内部仅在对齐已验证后赋给 `uint32_t*`）；拷贝段数据时用 `rd_le32` 读文件 + 对齐 32 位写目的内存，尾部不足 4 字节时用字读改写合并，兼容 ESP32-S3 IRAM 对对齐字访问的要求。

### 3.3 ELF32 头关键偏移（供 Python 负例变异精确打补丁）

| 字段 | 偏移 | 宽度 |
| --- | --- | --- |
| `e_ident`（magic[0..3]、class[4]、data[5]、version[6]） | 0 | 16B |
| `e_type` / `e_machine` | 16 / 18 | u16 |
| `e_entry` / `e_phoff` / `e_shoff` | 24 / 28 / 32 | u32 |
| `e_phentsize` / `e_phnum` / `e_shentsize` / `e_shnum` | 42 / 44 / 46 / 48 | u16 |
| Phdr：`type, offset, vaddr, paddr, filesz, memsz, flags, align` | 各 +0,4,8,12,16,20,24,28 | u32（项长 32B） |
| Dyn：`d_tag, d_val` | +0, +4 | i32/u32（项长 8B） |
| Sym：`st_name, st_value, st_size, st_info, st_other, st_shndx` | +0,4,8,12(u8),13(u8),14(u16) | 项长 16B |
| Rela：`r_offset, r_info, r_addend` | +0, +4, +8 | u32/u32/u32（项长 12B） |

### 3.4 加载核心配置、句柄与错误码（`src/elf_loader.h`）

```cpp
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "act_module_api.h"

namespace actelf {

enum ElfError : int32_t {
  ELF_OK = 0,
  ELF_ERR_BAD_MAGIC = 1,
  ELF_ERR_BAD_CLASS = 2,
  ELF_ERR_BAD_ENDIAN = 3,
  ELF_ERR_BAD_VERSION = 4,
  ELF_ERR_MACHINE = 5,
  ELF_ERR_ELF_TYPE = 6,             // P0 仅 ET_DYN
  ELF_ERR_PHDR = 7,                 // e_phentsize != 32 / e_phnum==0 / phdr 表越界
  ELF_ERR_SECTION_BOUNDS = 8,       // section 表整体越界或 e_shentsize != 40（内容不用于重定位）
  ELF_ERR_FILE_SIZE = 9,            // size < 52 或 size > max_file_bytes
  ELF_ERR_BOUNDS = 10,              // 通用 offset+len 越界或 32 位溢出
  ELF_ERR_NO_LOAD = 11,
  ELF_ERR_SEGMENT_BOUNDS = 12,      // p_offset+p_filesz > file_size
  ELF_ERR_SEGMENT_SIZE = 13,        // p_filesz > p_memsz
  ELF_ERR_SEGMENT_OVERLAP = 14,     // PT_LOAD [vaddr,vaddr+memsz) 原始范围重叠
  ELF_ERR_SEGMENT_LIMIT = 15,       // PT_LOAD 数 > max_load_segments 或 e_phnum > max_phnum
  ELF_ERR_ALIGNMENT = 16,           // p_align 非 2 幂、同余不满足、vaddr/p_offset/分配基址不对齐
  ELF_ERR_ADDR_OVERFLOW = 17,       // p_vaddr+p_memsz 或 align_up 溢出
  ELF_ERR_MEMORY_LIMIT = 18,        // 映射跨度 > max_image_bytes
  ELF_ERR_INTERP = 19,              // 含 PT_INTERP
  ELF_ERR_DYNAMIC_MISSING = 20,     // ET_DYN 缺 PT_DYNAMIC 或无有效 DT_NULL 终止
  ELF_ERR_DYNAMIC_BOUNDS = 21,      // 动态表/DT_RELA/DT_SYMTAB/DT_STRTAB 等不在文件支撑区
  ELF_ERR_DYNAMIC_NEEDED = 22,      // 含 DT_NEEDED（拒绝共享库依赖树）
  ELF_ERR_DYNAMIC_TAG = 23,         // 未允许动态 tag / DT_REL / DT_JMPREL / 非空 INIT_ARRAY 等
  ELF_ERR_RELA_FORMAT = 24,         // DT_RELAENT != 12 或 DT_RELASZ % 12 != 0 等
  ELF_ERR_RELOC_BOUNDS = 25,        // r_offset 未落在某 PT_LOAD memsz 内、跨界或地址非 4B 对齐
  ELF_ERR_UNSUPPORTED_RELOC = 26,   // 不在 0/3/5 白名单（detail_code 存类型码）
  ELF_ERR_SYMBOL_TABLE = 27,        // symtab/strtab/hash/syment/nchain/st_name 越界或无 NUL
  ELF_ERR_SYMBOL_NOT_EXPORTED = 28, // 未定义符号不在显式导出表（detail 存符号名）
  ELF_ERR_ENTRY_NOT_FOUND = 29,     // 找不到 act_module_entry 或 st_shndx==SHN_UNDEF
  ELF_ERR_ENTRY_TYPE = 30,          // 符号类型非 STT_FUNC/STT_NOTYPE 或 st_value 非 4 对齐
  ELF_ERR_ENTRY_RANGE = 31,         // 入口不在 PF_X PT_LOAD 的文件支撑 [p_vaddr, p_vaddr+p_filesz) 内
  ELF_ERR_ALLOC = 32,               // alloc_exec 返回空或分配结果未满足对齐
  ELF_ERR_STACK_BUDGET = 33,        // 调用前剩余栈 < min_stack_free_bytes
  ELF_ERR_PREPARE_EXEC = 34,        // prepare_exec（mprotect/cache 同步）失败
  ELF_ERR_API_ABI = 35,             // ActModuleApi 为空、版本或 struct_size 不符
  ELF_ERR_ARG = 36,                 // arg_len > 0 但 arg == NULL，或 arg_len 超上限
  ELF_ERR_BUSY = 37,                // 固件包装层重入（核心本身无全局状态，包装层返回）
  ELF_ERR_MEMORY_FAULT = 38,        // 逻辑分类标签：模拟器内 SIGSEGV/总线错误（由 Python 判定报告）
  ELF_ERR_BUDGET_EXCEEDED = 39      // 逻辑分类标签：模拟器墙钟预算超时（由 Python 判定报告）
};

const char* elfErrorName(ElfError e);     // 静态字面量："ELF_ERR_RELOC_BOUNDS" 等
const char* elfErrorText(ElfError e);     // 静态字面量：可读短说明，绝不返回堆内存

struct ElfLimits {
  uint32_t max_file_bytes;          // 默认 1024*1024 (1MB)
  uint32_t max_image_bytes;         // 默认 512*1024 (512KB)，映射总跨度上限
  uint32_t min_stack_free_bytes;    // 默认 12*1024；stack_free_bytes 回调存在时检查
  uint32_t max_arg_bytes;           // 默认 4096
  uint16_t max_phnum;               // 默认 64
  uint8_t  max_load_segments;       // 默认 16
  uint8_t  max_dynamic_entries;     // 默认 64（PT_DYNAMIC 项数上限，防死循环）
  uint16_t max_relocs;              // 默认 4096
  uint32_t max_symbols;             // 默认 4096（.dynsym 项数上限）
  uint32_t max_strtab_bytes;        // 默认 65536
};
void elfDefaultLimits(ElfLimits* out);

struct ElfExportSymbol {
  const char* name;              // 宿主静态字符串，必须 NUL 终止
  uintptr_t address;             // 宿主符号地址，必须非 0
  uint32_t min_api_version;      // 要求 ActModuleApi.abi_version >= 该值且非 0
};

struct ElfPlatformHooks {
  /* 分配连续、可读可写且可执行的内存块；size 为完整跨度（已按 4KB 页对齐上取整）。
   * align 为要求的最小对齐（核心传 16 或 64）。失败返回 nullptr。
   * 可执行能力由平台适配器负责：固件 MALLOC_CAP_EXEC|INTERNAL，QEMU 用 mprotect RWX。 */
  void* (*alloc_exec)(void* ctx, uint32_t size, uint32_t align);
  void  (*free_exec)(void* ctx, void* ptr, uint32_t size);
  /* 拷贝+重定位完成后、跳入口前调用：harness 做 mprotect(RWX) 页权限确认，固件做 cache 写回/同步。
   * 返回 true 表示成功。 */
  bool  (*prepare_exec)(void* ctx, void* base, uint32_t size);
  /* 可选：返回当前任务栈预计可用字节数；为 nullptr 时核心跳过栈余量门禁。 */
  uint32_t (*stack_free_bytes)(void* ctx);
  void* ctx;
};

struct ElfLoadedImage {       // 两阶段加载结果句柄
  void*     block_base;       // 已分配块起始地址（unload 后清零）
  uint32_t  block_size;       // 分配字节数（unload 后清零）
  uintptr_t load_bias;        // block_base - span_lo（uint32 模运算转 uintptr_t）
  uintptr_t entry_addr;       // 运行时入口函数地址
  uintptr_t exec_lo;          // 可执行 PT_LOAD 运行时起始（用于日志/QEMU PC trace 断言）
  uintptr_t exec_hi;          // 可执行 PT_LOAD 文件支撑结束上界
  uint32_t  span_lo_vaddr;    // 最小 align_down(p_vaddr, 0x1000)
  bool      loaded;
};

struct ElfImageInfo {         // 只读预检摘要（UI 列表/详情展示）
  uint16_t machine, type;
  uint32_t file_size, image_bytes, segment_count, reloc_count, entry_vaddr;
};

struct ElfRunResult {
  ElfError  error;            // ELF_OK 表示入口执行并返回；其他表示已拒绝或适配失败
  int32_t   exit_code;        // 仅 ELF_OK 时有效（模块 int32_t 返回值）
  uintptr_t entry_addr;       // 诊断用
  uintptr_t exec_lo, exec_hi; // 诊断用（卸载前记录）
  uint32_t  block_size;       // 本次占用跨度字节数（诊断用）
  bool      entry_called;     // 仅入口真正被调用才为 true
};

/* 只读预检：不分配内存、不执行。校验全部头部/段/动态表/重定位表范围/符号表/入口地址。
 * 注意：符号解析是否满足导出表属于运行时重定位阶段，inspect 不查宿主导出表。 */
struct ElfErrorDetail {
  ElfError code;        // 与返回值一致；未发生错误时为 ELF_OK
  uint32_t aux;         // 未知重定位类型码、动态 tag、phdr 下标等上下文数值
  char name[64];        // 相关符号名（有界拷贝且强制 NUL 结尾）或空串；绝不保存文件内部指针
};
void elfClearDetail(ElfErrorDetail* d);

/* 只读预检：不分配内存、不执行。校验头部/段/动态表/重定位表范围/符号表/入口 vaddr。 */
ElfError elfInspect(const uint8_t* data, uint32_t size,
                    const ElfLimits* limits_or_null,
                    ElfImageInfo* out_info,
                    ElfErrorDetail* detail = nullptr);

/* 加载 + 映射 + 重定位 + 入口解析 + prepare_exec；任何失败路径内部释放块并清零 handle。 */
ElfError elfLoad(const ElfPlatformHooks* hooks,
                 const ElfLimits* limits_or_null,
                 const uint8_t* data, uint32_t size,
                 const ElfExportSymbol* exports, uint32_t export_count,
                 ElfLoadedImage* out_loaded,
                 ElfErrorDetail* detail = nullptr);

/* 受控调用入口（要求 img->loaded == true）；调用者随后必须调 elfUnload。 */
ElfError elfCallEntry(const ElfLoadedImage* img,
                      const ElfPlatformHooks* hooks_or_null_for_stack_check,
                      const ActModuleApi* api,
                      const char* arg, uint32_t arg_len,
                      int32_t* out_exit_code,
                      ElfErrorDetail* detail = nullptr);

/* 幂等卸载：释放已分配块并把句柄清零；允许重复调用。 */
void elfUnload(const ElfPlatformHooks* hooks, ElfLoadedImage* io_loaded);

/* 一次性便利接口：elfLoad -> elfCallEntry -> elfUnload（任何路径保证释放）。 */
ElfError elfRun(const ElfPlatformHooks* hooks,
                const ElfLimits* limits_or_null,
                const uint8_t* data, uint32_t size,
                const ElfExportSymbol* exports, uint32_t export_count,
                const ActModuleApi* api,
                const char* arg, uint32_t arg_len,
                ElfRunResult* out_result,
                ElfErrorDetail* detail = nullptr);

}  // namespace actelf
```

**错误信息输出约定**：核心函数返回 `ElfError` 枚举，调用方用 `elfErrorName(err)`（稳定机器名字面量）和 `elfErrorText(err)`（静态可读说明）显示。可变上下文（如未导出符号名、不支持的 tag/重定位类型码）只写入调用方传入的栈上 `ElfErrorDetail`（`detail` 为可选参数，传 `nullptr` 时核心不写）；`.cpp` 内部只把 `detail` 指针透传给内部静态/私有错误填充函数，**不使用任何全局错误缓冲**，因此核心无全局可变状态、可重入，harness 与固件各自传自己的局部实例。

### 3.5 映射跨度、段拷贝与动态表契约

**PT_LOAD 预检与跨度计算**（全程用 `uint32_t` 加减前判断 `UINT32_MAX` 上溢，乘法用 `a != 0 && b > UINT32_MAX / a` 判断）：

1. `file_size` 必须 `>= 52 && <= limits.max_file_bytes`；`e_ident` 依次查 `\x7fELF`（逐字节比较 `0x7f,'E','L','F'`）、`ELFCLASS32`、`ELFDATA2LSB`、`EV_CURRENT`；`e_version == EV_CURRENT`；`e_machine == 94`；`e_type == ET_DYN`。
2. `e_phentsize == 32`，`1 <= e_phnum <= limits.max_phnum`，`uint64` 避免的写法：`e_phoff <= size` 且 `e_phnum <= (size - e_phoff) / 32`。
3. 若 `e_shnum != 0`：要求 `e_shentsize == 40`、`e_shoff <= size` 且 `e_shnum <= (size - e_shoff) / 40`（只校验表在文件内，**后续绝不读取任何 `Shdr` 内容**）；若 `e_shnum == 0` 则允许 `e_shoff` 任意（不要求 shstrndx）。
4. 遍历 phdr：
   - 遇 `PT_INTERP` 立即 `ELF_ERR_INTERP`。
   - `PT_LOAD` 且 `p_memsz == 0`：跳过映射（若 `p_filesz != 0` 因 `filesz <= memsz` 会报 `SEGMENT_SIZE`）；`PT_LOAD` 计数不得超过 `max_load_segments`（>16 报 `SEGMENT_LIMIT`）。
   - 校验 `p_filesz <= p_memsz`、`p_offset <= size` 且 `p_filesz <= size - p_offset`；`p_vaddr <= UINT32_MAX - p_memsz`；`p_offset` 与 `p_vaddr` 均满足 `(v & 3) == 0`（保证目的写 4 字节对齐，实测两个段偏移都是 `0x...7c` 均满足）。
   - `p_align` 若为 0 视为 1（标准 ELF 允许）；否则必须是 2 的幂 `(p_align & (p_align - 1)) == 0` 且满足同余 `p_vaddr % p_align == p_offset % p_align`（或用位运算 `((p_vaddr ^ p_offset) & (p_align - 1)) == 0` 避免 `%`）。
   - 至少一个含 `PF_X` 的 `PT_LOAD`。
5. 原始虚拟内存区间重叠检测：`n <= 16`，做 O(n²) 两两判断 `[v, v+memsz)` 交集非空即 `ELF_ERR_SEGMENT_OVERLAP`（按原始区间判断，不按页对齐后判断，允许相邻段共享页）。
6. 跨度固定用页大小常量 `kPageSize = 0x1000`：
   - `span_lo = min_i(align_down(p_vaddr_i, 0x1000))`（`v & ~0xfffu`）。
   - `span_hi = max_i(align_up(p_vaddr_i + p_memsz_i, 0x1000))`（先查 `end > 0xfffff000u` 防 `+0xfff` 溢出）。
   - `span_bytes = span_hi - span_lo`，要求 `span_bytes > 0 && span_bytes <= limits.max_image_bytes`。
7. 分配与加载偏移：
   - 调 `hooks->alloc_exec(ctx, span_bytes, 64)`，返回 `block_base` 必须非空且 `(uintptr_t)block_base % 64 == 0`（固件 `heap_caps_malloc` 默认对齐若只有 16B，则平台适配器在 `alloc_exec` 内多分配并对齐到 64B、记录原始指针供 `free_exec` 释放——见 3.8）。
   - `load_bias = (uintptr_t)(uint32_t)((uint32_t)(uintptr_t)block_base - span_lo)`（32 位无符号模运算，适配 `ET_DYN` `p_vaddr` 从 0 开始的情况：`load_bias == block_base`）。
   - 对每个非空 `PT_LOAD`：目的地址 `dst = (uint8_t*)block_base + (p_vaddr - span_lo)`；先把 `[0, p_filesz)` 从 `data + p_offset` 对齐字拷贝到 `dst`，再把 `[p_filesz, p_memsz)` 的 `.bss` 尾部清零（若 `p_memsz` 非 4 倍数，尾部余数字节做字内字节写掩码合并，不越出 `span_hi`）。
   - 相邻 PT_LOAD 共享页或间隔洞时，`span` 中间空洞保持分配器初值/零（在拷贝前先 `memset` 整个 `span_bytes` 为 0 更干净：核心自写 `zero_bytes` 按字清零，保证 `.bss` 和洞区确定）。

**`PT_DYNAMIC` 与动态标签白名单**：

- 必须恰好有 1 个 `PT_DYNAMIC`（多于 1 个报 `ELF_ERR_DYNAMIC_BOUNDS`）；其 `p_vaddr` 到 `p_vaddr+p_memsz` 必须完整落在某个 `PT_LOAD` 的**文件支撑**区 `[seg.vaddr, seg.vaddr+seg.filesz)` 内，从而能换算出唯一文件偏移 `dyn_off = seg.offset + (dyn.vaddr - seg.vaddr)`。`p_memsz % 8 == 0`，项数 `n = p_memsz/8` 满足 `2 <= n <= limits.max_dynamic_entries`（不足 `DT_NULL` 报 `DYNAMIC_MISSING`）。
- 逐项读 `d_tag/d_val`（`DT_NULL` 之前的有效项；遇到首个 `DT_NULL` 即停止解析，剩余填充项忽略；未遇到 `DT_NULL` 报错）：
  - **允许并记录单例值**：`DT_PLTGOT(3)`（记录但不做 PLT 重定位）、`DT_HASH(4)`、`DT_STRTAB(5)`、`DT_SYMTAB(6)`、`DT_RELA(7)`、`DT_RELASZ(8)`、`DT_RELAENT(9)`、`DT_STRSZ(10)`、`DT_SYMENT(11)`。关键单例 tag 重复出现且值不同 -> `ELF_ERR_DYNAMIC_TAG`。
  - **允许并忽略**：`DT_RELACOUNT`（只是相对重定位计数提示，绝不能只处理前 `DT_RELACOUNT` 条而漏掉后面的 GLOB_DAT！所有 `DT_RELASZ/12` 条都处理）、`DT_XTENSA_GOT_LOC_OFF(0x70000000)`、`DT_XTENSA_GOT_LOC_SZ(0x70000001)`（乐鑫 `.got.loc` 元数据，实测链接器自动输出，必须列入允许否则误杀正常模块）。
  - **显式拒绝**：`DT_NEEDED` -> `ELF_ERR_DYNAMIC_NEEDED`；`DT_PLTRELSZ`/`DT_JMPREL`（非零值）、`DT_PLTREL`、`DT_REL`、`DT_RELSZ`、非零 `DT_INIT_ARRAY`/`DT_INIT_ARRAYSZ`/`DT_FINI_ARRAY`/`DT_FINI_ARRAYSZ`、任何其他未列出的 tag -> `ELF_ERR_DYNAMIC_TAG`（`detail.aux = tag`）。

### 3.6 权威重定位、符号解析与入口契约（定死版）

#### A. 唯一权威重定位来源（防重复加基址）

1. **只从 `PT_DYNAMIC` 取 `DT_RELA` 与 `DT_RELASZ`**；从 `DT_NULL` 前的项读到。
2. 若 `DT_RELASZ` 非零但缺 `DT_RELA`，或 `DT_RELA` 存在但 `DT_RELASZ==0` -> `ELF_ERR_RELA_FORMAT`；若两者都无，则 `reloc_count = 0`（允许完全无重定位的极小模块）。
3. `DT_RELAENT` 若存在必须 `== 12`，否则 `ELF_ERR_RELA_FORMAT`；`DT_RELASZ % 12 != 0` 报错；条数 `<= limits.max_relocs`。
4. `DT_RELA` 的虚拟地址区间 `[rela_vaddr, rela_vaddr + relasz)` 必须完整落在某个 `PT_LOAD` 文件支撑区内（不是 `.bss`），换算文件偏移读取 `RelaDisk`。
5. **绝不从 `SHT_RELA`（section header）读取或应用任何重定位**。因此：
   - 同一 `.rela.dyn` 不会被应用两次；
   - 把测试模块 `e_shnum=0`（抹掉 section header 表）后仍然加载执行成功（作为专项测试）；
   - 修改非越界的 `SHT_RELA` 的 `sh_offset` 不影响加载结果。

#### B. 重定位执行规则（白名单 0 / 3 / 5，其余一律拒绝）

先解析公共字段：`sym_idx = r_info >> 8`，`type = r_info & 0xff`，目标虚拟地址 `r_offset`。

对每一条 Rela 依次校验：

1. **目标地址检查**：必须存在某个非空 `PT_LOAD` 使得 `seg.vaddr <= r_offset` 且 `r_offset - seg.vaddr <= seg.memsz - 4`（无下溢写法：`r_offset >= seg.vaddr && (r_offset - seg.vaddr) <= seg.memsz && seg.memsz - (r_offset - seg.vaddr) >= 4`，更稳妥先保证 `r_offset >= seg.vaddr` 后用 `seg.memsz - (r_offset - seg.vaddr) >= 4` 及 `seg.memsz >= 4`）；运行时写地址 `P_addr = block_base + (r_offset - span_lo)` 满足 `(P_addr & 3) == 0`。**不检查 `PF_W`**，因为 literal 池在 RX 段且此时尚未做只读保护。
   - `R_XTENSA_NONE(0)` 也先做目标范围检查，但不写内存（或仅当 `sym_idx==0` 时允许，否则 `UNSUPPORTED_RELOC`——规定 type 0 要求 `sym_idx == 0`，无写入）。
2. **`R_XTENSA_RELATIVE (5)`**：
   - 要求 `sym_idx == 0 && r_addend == 0`（实测乐鑫输出即 `sym=0, addend=0`；非零 `r_addend` 或 `sym_idx!=0` 返回 `ELF_ERR_UNSUPPORTED_RELOC`，`detail.aux = type`）。
   - 从目标内存读原 32 位值 `orig = read_u32_aligned(P)`（原值即未重定位虚拟地址，如 `0x16c`）。
   - 写入 `*P = orig + (uint32_t)load_bias`（32 位无符号模加法）。**严禁写成 `load_bias + r_addend`**。
3. **`R_XTENSA_GLOB_DAT (3)`**：
   - 要求 `sym_idx < nchain`（符号数上限与表长校验见下），读取 `dynsym[sym_idx]` 的 `st_name/st_value/st_info/st_shndx`。
   - 求符号值 `S`（32 位）：
     - 若 `st_shndx != SHN_UNDEF`（模块内部已定义符号）：`S = (uint32_t)(load_bias + st_value)`（`st_value` 需先验证落在已加载跨度内）。
     - 若 `st_shndx == SHN_UNDEF`：先在 `exports[0..export_count)` 中按 `strcmp_bounded` 精确匹配符号名（`st_name < DT_STRSZ`，并在 `dynstr` 内 `DT_STRSZ - st_name` 范围内找到 NUL；找不到 NUL 报 `ELF_ERR_SYMBOL_TABLE`）。找到且 `entry.address != 0 && entry.min_api_version > 0 && api_min_ok`（重定位阶段尚无 `api` 参数？见下方注）则 `S = (uint32_t)entry.address`。
       - 注：`elfLoad` 签名当前接收 `exports` 未接收 `api`，为简化规则：**导出表符号的 `min_api_version` 由平台外壳在构建 `exports` 表时与当前 `ACT_MODULE_API_VERSION` 核对**（不匹配项直接不放进表），核心只检查 `entry.min_api_version != 0 && entry.min_api_version <= ACT_MODULE_API_VERSION`。这样规则简单确定。
       - 若未找到导出项：若 `ELF32_ST_BIND(st_info) == STB_WEAK`（`(st_info >> 4) == 2`），则 `S = 0`（未定义弱符号解析为 0）；否则返回 `ELF_ERR_SYMBOL_NOT_EXPORTED`，`detail.name` 拷贝该符号名，`detail.code = 28`。
   - 写入公式：**`*P = S + (uint32_t)r_addend`**（32 位模运算）。实测 `extern uint32_t ext_word` 模块生成 `R_XTENSA_GLOB_DAT`、目标初值 0、模块通过该字面量/GOT 取 `&ext_word` 再取值，地址值写入后 `l32i` 正确读到宿主变量。
4. 其余任何类型（含 `R_XTENSA_32=1`、`JMP_SLOT=4`、`PLT=6`、`SLOT0_OP=20` 等）一律立即返回 `ELF_ERR_UNSUPPORTED_RELOC`，不跳过、不猜测。

#### C. 动态符号表遍历与入口解析契约

- 必须存在 `DT_SYMTAB`、`DT_STRTAB`、`DT_STRSZ` 且 `DT_STRSZ <= limits.max_strtab_bytes`、`DT_STRTAB > 0`。`DT_SYMENT` 若存在必须 `== 16`；缺省 `DT_SYMENT` 时按 16 处理（乐鑫链接器实测会输出 `DT_SYMENT=16`）。
- `symtab` 文件偏移由 `DT_SYMTAB` 经 PT_LOAD 文件支撑区换算。符号数量 `nchain` 确定：
  1. 若有 `DT_HASH`：确认 `hash_vaddr` 起 8 字节在文件支撑区，`nchain = read_le32(hash_off + 4)`（`nbucket` 不用于查找，无需解析哈希链，避免哈希链环攻击）；要求 `1 <= nchain <= limits.max_symbols` 且 `symtab` 后 `nchain*16` 字节完整位于同一 `PT_LOAD` 文件支撑区。
  2. 若无 `DT_HASH` 但 `strtab_vaddr >= symtab_vaddr` 且 `(strtab_vaddr - symtab_vaddr) % 16 == 0`：用 `nchain = (strtab_vaddr - symtab_vaddr) / 16`（同样校验 `nchain` 范围及表尾不超过 `PT_LOAD` 文件支撑）。
  3. 两者均不满足 -> `ELF_ERR_SYMBOL_TABLE`。
- 遍历 `i = 0..nchain-1`：
  - `st_name` 必须 `< DT_STRSZ`，且能在 `dynstr[st_name .. strsz)` 内找到 `NUL`（所有访问符号在进入比较前都验证字符串终止；预扫描一次全表字符串合法性更稳）。
  - 找到名为 `"act_module_entry"` 的符号（需 `st_shndx != SHN_UNDEF`，若出现多个同名定义符号则拒绝 `ELF_ERR_SYMBOL_TABLE`）：要求 `(st_info & 0xf) == STT_FUNC || == STT_NOTYPE`，且 `(st_value & 3) == 0`。
  - 入口虚拟地址必须落在某个 `PF_X` 的 `PT_LOAD` **文件支撑区** `[seg.vaddr, seg.vaddr + seg.filesz)` 内（即 `st_value >= seg.vaddr && st_value - seg.vaddr < seg.filesz`，排除 `.bss` 尾部和非可执行段），且包含入口的页范围在跨度内。
- 未找到合格符号 -> `ELF_ERR_ENTRY_NOT_FOUND`（缺符号）；类型或范围不符 -> `ELF_ERR_ENTRY_TYPE` / `ELF_ERR_ENTRY_RANGE`。
- `e_entry` 校验：若 `e_entry != 0`，要求它同样落在某个 `PF_X` `PT_LOAD` 文件支撑区内（否则 `ELF_ERR_ENTRY_RANGE`）；加载器不拿 `e_entry` 当入口调用。
- 入口运行时地址 `entry_addr = (uintptr_t)((uint32_t)load_bias + st_value)`。`elfCallEntry` 调用前再次验证 `entry_addr` 落在已加载句柄记录的 `[exec_lo, exec_hi)` 内且 4 字节对齐，然后直接：

```cpp
using EntryFn = int32_t (*)(const ActModuleApi*, const char*, uint32_t);
int32_t rc = reinterpret_cast<EntryFn>(img.entry_addr)(api, arg, arg_len);
```

- 实测入口反汇编为 `entry a1, 32 ... retw.n`，属于标准 windowed ABI 函数，普通 C 函数指针调用会正确使用 `call8/callx8` 并保存返回窗口（已在主理人与本次架构探测中实测验证）。

### 3.7 栈策略（P0 当前栈 + 余量门禁）与卸载语义

1. **P0 不做裸 SP 切换**：`elfCallEntry` 在当前宿主调用栈上直接进行上述 C 函数指针调用。
   - 若 `hooks` 和 `hooks->stack_free_bytes` 非空，调用前查询剩余栈字节数 `free_b`，若 `free_b < limits.min_stack_free_bytes`（默认 12KB）立即返回 `ELF_ERR_STACK_BUDGET` 且不跳入口（`out_result->entry_called = false`）。
   - 固件适配器在调用入口前后记录栈上局部变量的哨兵值/栈顶水位（或读取任务栈高水位前后差值用于日志），判断栈没有被写穿；harness 在 harness 主栈上放置局部 `volatile uint32_t stack_canary[16]` 并初始化后检查不变。
   - 独立栈切换（正确维护 Xtensa window overflow linkage 链的 trampoline）留作 P1 专项课题，不在 P0 用脆弱汇编冒险。
2. **P0 一次性生命周期**：`elfLoad`（分配、拷贝、BSS 清零、重定位、`prepare_exec`、入口解析）→ `elfCallEntry` → `elfUnload`。
   - `elfLoad` 内部使用单出口清理（或小 RAII guard）：在 `loaded=true` 之前任何一步失败，都调用一次 `free_exec` 并清零 `ElfLoadedImage`，保证负例零泄漏。
   - `elfCallEntry` 自身不释放内存（允许测试在释放前检查模块全局变量），由调用方负责调 `elfUnload`；`elfRun` 把这三步绑定并在所有返回路径保证 `elfUnload`。
   - 模块全局变量不跨次保留：每次重新 `elfLoad` 都重新从文件字节拷贝 `.data`、清零 `.bss` 与重定位新副本。`repeat_globals` 测试在同一进程内连续 `elfLoad->elfCallEntry->elfUnload` 两次验证结果相同且 `live_blocks == 0`。
   - 卸载前模块代码块必须已退出（P0 同步返回即退出）；**禁止**把模块内函数指针存成 Activity 回调、定时器或注册进 `AppRegistry`。

### 3.8 固件外壳与 `ActModuleApi` 适配（`module_elf.h/.cpp`）

```cpp
// src/module_elf.h（Arduino 侧，仅外壳使用 String）
#pragma once
#include <Arduino.h>
#include "elf_loader.h"

struct ElfModuleRunSummary {
  bool ok = false;
  int32_t exit_code = 0;
  actelf::ElfError error = actelf::ELF_OK;
  uint32_t duration_ms = 0;
  uint32_t block_bytes = 0;
  bool log_truncated = false;
  String err_name;      // elfErrorName
  String message;       // 可读摘要（含 detail.name 或错误说明）
  String log_text;      // 截断后的宿主日志（<=512B，保证 NUL 终止）
};

/* 只读检查：读 SD 文件到临时缓冲，调用 actelf::elfInspect，释放文件缓冲，不执行。 */
bool elfModuleInspectFile(const char* path, uint32_t* out_size, String& err_text);

/* 显式确认后一次性运行。内部：读文件 -> elfLoad -> 立即关闭并释放文件字节缓冲 ->
 * elfCallEntry -> elfUnload；每次成功/失败路径均释放块并确认零残留。 */
bool elfModuleRunFile(const char* path, const char* arg, uint32_t arg_len,
                      ElfModuleRunSummary& out);
```

**固件内存与 cache 适配规则**：

1. **路径归一化**：POSIX `opendir` 用 `String(ACT_FS_ROOT) + "/modules"`（即 `/sdcard/.act.data/modules`）；`SD_MMC.open` 统一用应用层路径。适配器收到路径若以 `"/sdcard"`（`SD_MOUNT`）开头则去掉该前缀转成 `"/.act.data/modules/..."` 再调 `SD_MMC.open`；`module.cpp` 新加的 `.elf` 条目在 `ActModuleInfo.path` 中直接保存 `"/.act.data/modules/<name>"` 应用层路径（`.bin` 旧条目原行为不动）。`store.h` 注释与 PRD 1.1 均确认 `SD_MMC` 接口应传以 `/` 开头的应用层路径。
2. **文件缓冲**：文件大小限制在 `[52, 1MB]`；文件字节缓冲用普通 `malloc`/`free`（可落 PSRAM，反正只读不执行），循环 `f.read` 读满 `size`，读完立即 `f.close()`。用 `elfLoad` 完成映射后**先 `free` 文件字节缓冲再 `elfCallEntry`**，降低跳转时的 RAM 峰值。
3. **可执行块分配**：`alloc_exec` 回调用 `heap_caps_malloc(size + 64, MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC)`（头文件 `<esp_heap_caps.h>`）。若返回指针未按 64B 对齐，对齐指针放在原指针后的对齐位置，把原始指针存放在块前预留的 16B 私有头里（因此 `alloc_exec` 用 `size + 64 + 16` 分配，私有头用对齐 32 位存原指针与请求大小）；`free_exec` 从私有头取回原指针调 `heap_caps_free`。若分配返回空 -> `ELF_ERR_ALLOC`（错误文本含请求字节数），**绝不回退到 `MALLOC_CAP_SPIRAM` 执行代码**。默认 `max_image_bytes` 512KB 是上限，真机可用内部 IRAM/DRAM 执行区远小于 512KB 时由分配失败清晰报错。
4. **cache 同步（`prepare_exec`）**：本工程 PlatformIO `espressif32` 平台清单为 9.x（Arduino 3 / ESP-IDF 5 系）。在 `<esp_idf_version.h>` 分支：
   - IDF >= 5：`#include <esp_cache.h>`，依次调用 `esp_cache_msync(base, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M)` 和 `esp_cache_msync(base, size, ESP_CACHE_MSYNC_FLAG_DIR_M2C)`（分开两次调用，两个返回 `esp_err_t` 都检查 `== ESP_OK`；覆盖 D-cache 写回与 I-cache 失效）。若编译环境中常量名有差异，工程师以实际 `<esp_cache.h>` 声明核对，不得静默忽略返回值。
   - IDF < 5 兜底：`#include <rom/cache.h>` 调 `Cache_WriteBack_Addr((uint32_t)base, size)`。
   - 本沙箱 `.pio` 下尚无 `framework-arduinoespressif32` 头文件，故 `module_elf.cpp` 的 Arduino/ESP-IDF 编译需在 framework 包可用环境执行 `pio run -e esp32s3` 最终确认（见第 11 节诚实边界）。核心 `elf_loader.cpp` 不依赖这些头，QEMU 测试不受 framework 下载影响。
5. **固件 `ActModuleApi` 实现**：
   - `log_write(data, len)`：`data == nullptr && len > 0` 直接返回；循环最多拷入静态 `char s_log[513]` 剩余空间（`cap = 512`），满则置 `log_truncated = true` 并停止写入（永不越界），末尾 `s_log[stored] = '\0'`；遇到 NUL 后仍可继续按字节存储（展示时按 C 字符串截到首个 NUL，保持可读）。
   - `host_mix(a, b)`：返回 `(a * 0x45d9f3bU) ^ (b + 0x9e3779b9U)`（`uint32_t` 运算自然模 2^32）。
   - `arg_view(out_len)`：返回当前调用的静态保存 `s_cur_arg`，`*out_len = s_arg_len`（`out_len` 非空时写）。
   - `exports` 显式导出表（P0 固件可给空表 `count=0`，因为宿主能力已通过 `ActModuleApi` 表提供；如需测试 `R_XTENSA_GLOB_DAT` 路径，可导出一个非静态 `uint32_t` 宿主计数器如 `"act_host_counter"`，固件默认 `count=0` 最安全）。
6. **栈水位检查**：`stack_free_bytes` 回调调用 `uxTaskGetStackHighWaterMark(NULL)`，工程师按本工程 `<freertos/task.h>` 中该函数注释确认返回单位（FreeRTOS 原版为字，部分 IDF 版本按字节）后换算成字节；若换算结果小于 `min_stack_free_bytes`（默认 12KB），返回 `ELF_ERR_STACK_BUDGET`，在 UI 显示“当前栈余量不足，拒绝运行”。

### 3.9 Mermaid 类图（核心类型与关系）

```mermaid
classDiagram
    class ActModuleApi {
      +uint32_t struct_size
      +uint32_t abi_version
      +ActLogWriteFn log_write
      +ActHostMixFn host_mix
      +ActArgViewFn arg_view
    }
    class ElfLimits {
      +uint32_t max_file_bytes
      +uint32_t max_image_bytes
      +uint32_t min_stack_free_bytes
      +uint16_t max_load_segments
      +uint32_t max_symbols
    }
    class ElfPlatformHooks {
      +alloc_exec(size, align) void*
      +free_exec(ptr, size) void
      +prepare_exec(base, size) bool
      +stack_free_bytes() uint32_t
      +void* ctx
    }
    class ElfExportSymbol {
      +const char* name
      +uintptr_t address
      +uint32_t min_api_version
    }
    class ElfLoadedImage {
      +void* block_base
      +uint32_t block_size
      +uintptr_t load_bias
      +uintptr_t entry_addr
      +uintptr_t exec_lo
      +uintptr_t exec_hi
      +bool loaded
    }
    class ElfRunResult {
      +ElfError error
      +int32_t exit_code
      +uint32_t block_size
      +bool entry_called
    }
    class ElfErrorDetail {
      +ElfError code
      +uint32_t aux
      +name_buffer: char[64]
    }
    class ElfLoaderCore {
      +elfInspect(data, size, limits, info) ElfError
      +elfLoad(hooks, limits, data, size, exports, count, out, detail) ElfError
      +elfCallEntry(img, hooks, api, arg, len, rc, detail) ElfError
      +elfUnload(hooks, img) void
      +elfRun(hooks, limits, data, size, exports, count, api, arg, len, out, detail) ElfError
    }
    class ModuleElfWrapper {
      +elfModuleInspectFile(path, outSize, err) bool
      +elfModuleRunFile(path, arg, len, outSummary) bool
    }
    class ElfRunnerApp {
      +int mode
      +bool confirm_armed
      +onIntent(intent) void
      +event(e) bool
      +draw(canvas) void
    }

    ElfLoaderCore --> ElfLimits : 读取约束
    ElfLoaderCore --> ElfPlatformHooks : 分配/释放/prepare_exec
    ElfLoaderCore --> ElfExportSymbol : GLOB_DAT 符号解析
    ElfLoaderCore --> ElfLoadedImage : 生成与卸载句柄
    ElfLoaderCore --> ElfRunResult : 一次性结果
    ElfLoaderCore --> ElfErrorDetail : 可选错误详情
    ElfLoaderCore ..> ActModuleApi : 入口参数透传
    ModuleElfWrapper --> ElfLoaderCore : 适配 ESP32-S3 SD/IRAM
    ModuleElfWrapper --> ActModuleApi : 提供固件宿主回调表
    ElfRunnerApp --> ModuleElfWrapper : 校验展示与确认后调用
```

---

## 4. 程序调用流程与模拟器验证设计

### 4.1 模块构建期（开发者与测试脚本共用预设）

```mermaid
sequenceDiagram
    autonumber
    participant Dev as 开发者 / Python 驱动
    participant TC as toolchain.py / build.sh
    participant GCC as xtensa-esp32s3-elf-gcc/g++
    participant LD as ld.bfd (内置)
    participant Strip as xtensa-esp32s3-elf-strip
    participant RE as readelf / Python 头校验

    Dev->>TC: 指定模块源文件 (.c / .cpp) 与输出目录
    TC->>TC: 按顺序探测工具链: XTENSA_TOOLCHAIN_DIR/XTENSA_GCC -> /opt/xtensa-esp/bin -> PATH -> ~/.platformio/...
    alt 找不到 gcc/g++
        TC-->>Dev: 明确报错（打印已探测路径与安装/环境变量指引），绝不 skip
    end
    TC->>GCC: 编译 -O2 -fPIC -fno-builtin -fno-stack-protector (-fno-exceptions -fno-rtti)
    GCC-->>TC: 目标文件 (.o)
    TC->>LD: 链接 -nostdlib -nostartfiles -shared -Wl,--gc-sections -Wl,-e,act_module_entry -Wl,--export-dynamic ... -lgcc
    Note over LD: 若模块引用未定义外部函数会触发 PLT 断言；ABI 规定只经 api->fn 调用
    LD-->>TC: ET_DYN Xtensa ELF32（含 PT_DYNAMIC、.dynsym、.rela.dyn）
    TC->>Strip: --strip-debug --remove-section=.comment/.xt.lit/.xt.prop
    TC->>RE: 检查 e_machine=94, e_type=3, PT_LOAD, DT_SYMTAB/DT_RELA 存在
    RE-->>Dev: 记录 sha256、readelf -l -r -d 摘要，复制进测试嵌入数组
```

### 4.2 测试期：Python → QEMU Xtensa harness → 交叉编译加载核心 → 模块机器码

```mermaid
sequenceDiagram
    autonumber
    participant Py as tests/test_elf_loader.py (x86 Python)
    participant Build as xtensa-g++ / strip / cases_blob 生成器
    participant Q as qemu-xtensa (独立子进程)
    participant H as harness_main.cpp (Xtensa C++)
    participant L as src/elf_loader.cpp (同一核心源码交叉编译)
    participant M as 测试模块 act_module_entry (Xtensa ELF)

    Py->>Build: 编译 src/elf_loader.cpp + harness_main.cpp + xtensa_runtime.S 为静态 harness
    Note over Build,Q: harness 默认链接地址（0x400000 附近），禁止 -Ttext=0x40000000
    Py->>Py: 编译各测试模块 ELF、strip、计算 sha256；按字段偏移变异生成 >=18 个负例字节数组
    Py->>Build: 生成 cases_blob.h（含字节数组、大小、用例名），重新链入 harness
    Py->>Q: subprocess.run([qemu, harness, case_name], timeout=3s)（正向 trace 轮加 -d in_asm,nochain -D trace.log）

    alt 正向用例（basic / globals / host_api / export_sym）
        Q->>H: 从初始栈启动 _start -> harness_main
        H->>H: 初始化 brk 跟踪分配器、guard 页 PROT_NONE、canary、ActModuleApi
        H->>L: elfLoad(hooks, limits, blob, size, exports, count, &img, &detail)
        L->>L: 校验 ELF/phdr/PT_LOAD/动态 tag/DT_RELA/白名单重定位/.dynsym 入口
        L->>H: alloc_exec(span_bytes, 64)（内部 brk 扩页 + mprotect RWX）
        L->>L: 段拷贝 + BSS 清零 + *P 重定位写入（仅一次）
        L->>H: prepare_exec(base, size)（mprotect 确认 + 栈余量记录）
        L-->>H: ELF_OK + ElfLoadedImage(entry_addr, load_bias...)
        H->>Py: stdout 打印 ELF_INFO exec_lo=... exec_hi=... entry=...
        H->>M: elfCallEntry: 函数指针 entry(api, arg, arg_len)（callx8）
        M->>H: api->log_write / api->host_mix / api->arg_view 间接回调
        H-->>M: 回调返回（window 寄存器正确恢复）
        M-->>H: 返回 int32_t rc
        H->>L: elfUnload(hooks, &img) -> free_exec
        H->>H: 校验 redzone canary==0xA5、live_blocks==0
        H-->>Py: 打印 RESULT outcome=ran rc=... live=0 canary=1，随后 exit(0)
        Py->>Py: 断言 returncode==0、rc/日志 hex 匹配、canary/live 通过，并解析 trace.log 有 PC 落在 [exec_lo, exec_hi) 内
    else 结构/重定位/符号负例（>=18 个）
        Q->>H: 启动指定负例
        H->>L: elfLoad(...)（故意不调用 elfCallEntry，绝不跳坏 ELF 入口）
        L-->>H: 返回非零 ElfError + detail（内部已释放块）
        H->>H: elfUnload 幂等清理 + 查 canary/live==0
        H-->>Py: RESULT outcome=reject err=<code> detail=<name> live=0 canary=1，exit(0)
        Py->>Py: 断言精确错误码（及未导出符号名出现在 detail），无泄漏/canary 破坏
    else 死循环模块（mod_spin）
        Q->>H: 加载成功并跳入入口后无限循环
        Py->>Q: subprocess timeout(3.0s) 到期抛 TimeoutExpired 并杀死子进程
        Py->>Py: 断言捕获 TimeoutExpired、未出现 RESULT outcome=ran / CASE_OK 完成标记，记录 ELF_ERR_BUDGET_EXCEEDED(wall_clock)
        Py->>Q: 新开 qemu-xtensa 进程跑 basic
        Q-->>Py: basic 通过（证明系统与后续加载不受影响）
    else 越界写模块（mod_oob）
        Q->>H: 执行写 0x7fff0000 -> 触发 SIGSEGV，进程异常终止
        Py->>Py: 断言 returncode < 0 或非零（如 -11/139）、无完成标记，记录 ELF_ERR_MEMORY_FAULT 分类
        Py->>Q: 新开 qemu-xtensa 进程跑 basic
        Q-->>Py: basic 通过
    end
```

### 4.3 固件侧加载流程（文件管理 / 设置页 → 确认页 → 运行与回传）

```mermaid
sequenceDiagram
    autonumber
    participant User as 用户
    participant Files as apps_files.cpp
    participant Set as apps_net.cpp 设置页
    participant Mgr as AppManager / AppRegistry
    participant UI as elfRunnerApp (固件内置确认页)
    participant Wrap as module_elf.cpp 外壳
    participant Core as elf_loader.cpp 核心
    participant SD as SD_MMC

    Note over SD,UI: modulesScan() 只扫描 .bin(校验ACTM/CRC) 与 .elf(调 elfInspectFile 填 verified/note)，绝不执行
    alt 从文件管理进入
        User->>Files: 点按或打开 .elf 文件（或外部 IA_EDIT .elf）
        Files->>Mgr: startActivity(Intent(IA_OPEN, "elfrun", fullPath))
    else 从设置页进入
        User->>Set: 选择新增项 "原生模块" (idx=14)
        Set->>Mgr: startActivity(Intent(IA_OPEN, "elfrun")) (data 为空)
    end
    Mgr->>UI: push -> create -> onIntent(intent)

    alt intent.data 为空（列表模式）
        UI->>UI: 读取 modulesAt() 中 format==ELF 的项，显示文件名/大小/校验状态/note
        User->>UI: 点选某个 .elf -> 进入详情状态（仍未执行）
    else intent.data 非空（详情模式）
        UI->>Wrap: elfModuleInspectFile(path)
        Wrap->>SD: 读文件（<=1MB）-> 读毕关闭 File
        Wrap->>Core: elfInspect(data, size) -> 释放文件缓冲
        Core-->>Wrap: ELF_OK 或具体错误码
        Wrap-->>UI: 展示文件名、大小、"ELF 校验通过"或错误原因、模式"一次性运行"
    end

    User->>UI: 第一次确认（触摸"运行 ELF"或按键）
    UI->>UI: 置 confirm_armed=true，显示"未签名原生代码仅在受信来源下运行，再按一次确认"
    User->>UI: 第二次确认
    UI->>UI: confirm_armed=false，置运行中状态
    UI->>Wrap: elfModuleRunFile(path, arg=nullptr, arg_len=0, summary)
    Wrap->>SD: 读完整 ELF 到临时缓冲并关闭文件
    Wrap->>Core: elfLoad(固件 hooks, limits, data, size, 空exports)
    Core->>Core: 内部 SRAM MALLOC_CAP_EXEC 分配、映射、重定位、cache 同步前准备
    Core-->>Wrap: ElfLoadedImage（失败则已自释放）
    Wrap->>Wrap: 释放文件缓冲（降低峰值）；检查 s_running 防重入并置 true
    Wrap->>Core: elfCallEntry(img, hooks, &api_table, nullptr, 0, &rc)
    Core->>Core: stack_free_bytes 检查 >= 12KB
    Core->>Core: 间接调用入口 -> 模块执行并回调 log_write/host_mix
    Core-->>Wrap: ELF_OK + exit_code（或调用前错误码）
    Wrap->>Wrap: s_running=false，log 写入 s_log(<=512B)
    Wrap->>Core: elfUnload(hooks, &img)（free_exec 释放可执行块）
    Wrap-->>UI: ElfModuleRunSummary{ok, exit_code, error, log_text, message}
    UI->>UI: 结果页显示 ok、返回码或错误名/中文说明、耗时、日志摘要（不自动重跑）
    User->>UI: 结果页按 BACK
    UI->>Mgr: mgr.finish(IntentResult(0, summary.ok, summary.message))（或弹栈前通知父页 onResult）
```

> 注：`AppManager::finish()` 会覆盖 `requestCode` 为发起时的 `requestCode` 并调用父 Activity 的 `onResult`；确认页本身由 `IA_OPEN` 以默认 requestCode=0 启动，因此 `finish(IntentResult(0, ok, summary.message))` 完全符合 `intent.h`/`manager.cpp` 现有语义。详情页未运行时按 BACK 返回 `false`（由 `AppManager` 默认 `finish(IntentResult())` 回传 `ok=false`）。

---

### 4.4 Xtensa 测试宿主 harness：syscall 与启动汇编契约（`tests/elf/xtensa_runtime.S`）

- **Xtensa Linux syscall 寄存器**：系统调用号在 `a2`；参数 1..6 依次在 **`a6, a3, a4, a5, a8, a9`**；返回值在 `a2`（出错返回负 errno 或 brk 返回旧 break）；指令为 `syscall`。
- 编号固定：`write=13`、`brk=83`、`mprotect=82`、`exit=118`（`exit_group=119` 可选）。**不用 `mmap2`**（已实测 `MAP_ANONYMOUS` 值不对时报 EBADF）。
- 独立汇编函数规则：除 `_start` 外的 C 可调用包装函数必须 `entry a1, 32` 与 `retw.n` 配对（`entry` 指令地址需 `.align 4`），不能用内联汇编依赖会被 `-O2` 优化的寄存器模板。
- **标准 3 参数包装巧记**（进入函数时参数本就在 `a2,a3,a4`，目标布局要求参数在 `a6,a3,a4`，只需先搬 `a2` 再写调用号，顺序无覆盖冲突）：

```asm
    .text
    .globl act_sys_mprotect
    .align 4
act_sys_mprotect:           # C 原型: int32_t act_sys_mprotect(uint32_t addr, uint32_t len, uint32_t prot)
    entry a1, 32            # 进入后参数1=a2, 参数2=a3, 参数3=a4
    mov.n a6, a2            # arg1(addr) -> a6；arg2 已在 a3、arg3 已在 a4
    movi.n a2, 82           # syscall nr -> a2
    syscall
    retw.n                  # 返回结果在 a2，由 retw 正常带回调用者
```

  - `act_sys_write(fd, buf, len)`：同构，`mov.n a6, a2`、`movi.n a2, 13`、`syscall`、`retw.n`。
  - `act_sys_brk(addr)`：参数在 `a2` -> `mov.n a6, a2`、`movi.n a2, 83`、`syscall`、`retw.n`。
  - `act_sys_exit(code)`：声明 `noreturn`；`entry a1, 32`、`mov.n a6, a2`、`movi.n a2, 118`、`syscall` 后加死循环 `j .` 兜底（正常不返回）。
  - **`_start` 特例**：内核把进程初始栈交给 `_start`，没有调用者窗口。`_start` **不写 `entry`/`retw.n`**：先 `movi a6,-16; and a1,a1,a6; addi a1,a1,-32` 对齐 SP，再从初始栈读 `argc`/`argv`（初始栈 `sp` 原值需在对齐前先存到 `a7`：`mov a7, a1` -> 对齐 -> `l32i a2, a7, 0` 取 `argc`、`addi a3, a7, 4` 取 `argv`），调 `call8 harness_main`（原型 `extern "C" int harness_main(int argc, const char** argv)`），把返回码放进 `a6`、调 `exit=118` syscall，最后死循环兜底。

### 4.5 harness 链接、freestanding 支撑与跟踪分配器

- harness 编译/链接命令（由 `toolchain.py` 统一生成）：

```bash
xtensa-esp32s3-elf-g++ -std=gnu++17 -O2 -fno-exceptions -fno-rtti -fno-builtin \
  -fno-stack-protector -ffreestanding -nostdlib -nostartfiles -static \
  -Wl,-e,_start -Iinclude -Isrc -I.pio/elf-tests/generated \
  src/elf_loader.cpp tests/elf/harness_main.cpp tests/elf/xtensa_runtime.S \
  -o .pio/elf-tests/harness -lgcc
```

  - **不指定 `-Ttext`**（QEMU 默认把静态 ELF 加载在 `0x00400000` 附近，远低于用户 VA 上限 `0x3fffffff`）。
  - `-lgcc` 放最后用于提供 32/64 位除法等编译器运行时例程；`-nostdlib` 不会链入 newlib，因此 harness 必须自己提供 `extern "C"` 的 `memcpy`、`memset`、`memmove`、`memcmp`、`strlen` 最小实现（防 GCC 结构体拷贝生成 `memcpy` 调用，同时避免 newlib `_write_r/_sbrk` 等系统桩未定义）。链接后脚本执行 `nm -u harness` 断言**未定义符号列表为空**。
- harness 分配器（基于 `brk` + `mprotect`，支持少量固定槽位复用）：
  - 启动时读 `cur = act_sys_brk(0)`（返回当前 break），向上对齐 0x1000 为 `brk_cursor`，调用 `act_sys_brk(brk_cursor)` 同步真实 brk。
  - `alloc_exec(ctx, size, align)`：分配布局（全部页大小 `P=0x1000`）：

    ```text
    [低 guard 1 页：PROT_NONE]
    [data_pages = align_up(size + 128, P) 页：RWX，mprotect(..., 7)]
    [高 guard 1 页：PROT_NONE]

    block_base = data_pages_start + 64   (64 字节对齐)
    低 redzone = [block_base - 64, block_base) 共 64 字节填 0xA5
    高 redzone = [block_base + size, block_base + size + 64) 共 64 字节填 0xA5
    ```

    - `total = P + data_pages + P`，调用 `act_sys_brk(brk_cursor + total)` 并检查返回值 `== brk_cursor + total`。
    - 对中间数据页调 `act_sys_mprotect(data_start, data_pages, 7)` 断言 `== 0`；对两端 guard 页调 `act_sys_mprotect(guard_addr, P, 0)` 断言 `== 0`。
    - 记录槽位 `{block_base, size, low_guard, data_pages, active=true}`（固定数组 `MAX_TRACK_SLOTS=16`，优先复用 `active==false` 且页尺寸相同的槽位，或简单复用未 active 槽位时只把对应数据页 `mprotect` 为 RWX 并检查首尾 guard 仍为 PROT_NONE——**槽位区间地址不同，每次 slot 绑定固定区间**；最简单方案：`slots[16]` 初始化时不预分配，首次使用按槽位下标预留固定 `slot_span = 0x100000`（1MB 虚拟地址空间，QEMU 用户态足够 16 个共 16MB）连续 brk 区间，槽内偏移复用，超出固定槽位报错）。推荐后者：16 个固定槽位区间通过一次性 `brk` 扩展保留（纯虚拟地址预留，未写入页不占物理内存），避免 `brk` 无限增长和碎片。预留在测试开始时一次完成（`16 * 2MB = 32MB` 虚拟跨度），每个槽位内部对数据页 `mprotect`、guard 页 `PROT_NONE`；释放时把该槽数据页恢复填 0 并把槽位 `active=false` 供下次复用（下次 alloc 重新写 redzone 和 RWX 权限）。
  - `free_exec(ctx, ptr, size)`：按 `ptr` 精确匹配 active 槽位；匹配失败置全局 `alloc_error=true`；匹配成功先**检查 128 字节 redzone 全部等于 `0xA5`**（若被改坏，置 `canary_ok=false`），然后把槽位标记为 `active=false`、`live_blocks--`、`free_calls++`。不缩小 brk（由槽位复用控制上界）。
  - 统计字段：`alloc_calls`、`free_calls`、`live_blocks`（每次 alloc active +1、free -1）、`canary_ok`（初值 true）。每个测试用例开始时记录初始 `live_blocks`（正常为 0），结束断言 `live_blocks == initial_live` 且 `free_calls == alloc_calls`（针对该用例增量）且 `canary_ok==true` 且 `alloc_error==false`。
  - 由于正向单块映射跨度默认几 KB～几十 KB，远小于 1MB 槽位跨度，槽位完全够用；跨次复用同一槽位地址也验证了旧 `.bss`/指针不会残留。

### 4.6 harness 模式与 stdout 协议

命令行参数 `argv[1]`：

- `"list"`：打印所有内嵌用例名（每行 `CASE <name>`）并以 0 退出；供 Python 自检生成的 blob 表完整。
- `"<case_name>"`：执行单个用例。正向、重载、可预期被拒绝的负例都在进程内完成并打印结构化行；死循环与越界故障用例一旦跑飞/被杀，由 Python 从外部观察结果。
- `"all"`：**只运行非致命的安全用例**（正向 + 重载 + 所有结构/重定位/符号负例）并在每个后打印 `CASE_PASS <name>`；**跳过 `spin` 和 `oob`**（它们在 all 模式中由 harness 明确打印 `SKIP_FATAL_ISOLATED` 并交由 Python 独立进程测试，不算测试跳过——Python 驱动仍对每个用例独立调进程断言，因此验收上没有任何静默 skip）。

输出协议（均为单行 ASCII，Python 解析键值对）：

```text
INFO toolchain_abi=xtensa windowed=1
ELF_INFO case=<name> sha256=<64hex from blob table> etype=3 machine=94 span_lo=0x... exec_lo=0x... exec_hi=0x... entry=0x... load_bias=0x... blocksz=...
LOG_HEX case=<name> len=<bytes> hex=<lowercase hex 字符串>
RESULT case=<name> outcome=ran|reject err=<int> err_name=<ELF_ERR_...> rc=<int32> detail=<可打印安全文本> live=<n> canary=<0|1> entry_called=<0|1>
CASE_OK <name>                # 仅当 harness 自身检查全部满足时打印（紧接 RESULT 前）
```

- harness 对非预期内部失败（如 `live != 0`、canary 坏、未预期的 `elfLoad` 成功）返回非零退出码且**不打印 `CASE_OK`**。
- 对 `outcome=reject` 的负例：harness 只调 `elfLoad`（若意外返回 `ELF_OK`，立刻 `elfUnload`，打印 `outcome=ran_unexpected` 并返回退出码 90，不调用入口），故负例 ELF 绝不可能在负例矩阵中被跳进去执行。另用一个 harness 特殊自测名 `self_error_text` 调用 `elfErrorName/elfErrorText` 验证非空且互不相同（抽样）。
- 对正例：harness 调 `elfRun`（测试一次性便利封装）或显式三步 `elfLoad -> elfCallEntry -> elfUnload`——建议 harness 正例走显式三步以便在卸载前核对 `img.entry_addr` 打印准确，另外单独一个 `run_api_smoke` 用例直接调 `elfRun` 验证封装本身。
- `mod_globals` 重载测试用例名 `repeat_globals`：在同一 harness 进程里用同一 ELF blob 连续执行两次完整的 `elfLoad -> elfCallEntry -> elfUnload`，检查两次 `rc` 都等于初值预期、第二次 `.bss` 仍为零、两次 `live` 增量最终都为 0，打印 `REPEAT_OK first_rc=<v> second_rc=<v>`。

### 4.7 正向测试模块与验收点（≥3，本设计 5 个正向 + 重载 + no-shdr）

| 用例名 | 源文件 / 构造 | 关键行为 | Python 断言 |
| --- | --- | --- | --- |
| `basic` | `mod_basic.c` | 入口只做整数运算返回 `0x12345678`（305419896），验证 PC 真进入模块执行 | exit=0、`RESULT outcome=ran rc=305419896 entry_called=1 live=0 canary=1`；trace.log 存在 `0x<pc>:` 位于 `[exec_lo, exec_hi)` 内 |
| `globals` | `mod_globals.c` | `static uint32_t s_data = 7; static uint32_t s_bss[8];`：先断言 `s_data==7 && s_bss` 全 0，写 `s_bss[i]=i+1`，`s_data+=3`，返回 `s_data + sum(s_bss)` = `10+36=46` | `rc==46`（实际以模块确定公式为准，文档示例值固定即 46）；trace 命中 `[exec_lo, exec_hi)` |
| `repeat_globals` | 同一 `mod_globals.elf` 连续加载运行两次 | 第一次执行把 `s_data` 改成 10、`s_bss` 写脏后释放；第二次重新加载 | 两次都返回 `46`，`REPEAT_OK`，无泄漏、canary 完好（证明 `.data/.bss` 不跨次残留） |
| `host_api` | `mod_host_api.cpp`（C++ 入口 `extern "C"`） | 调 `api->log_write((const uint8_t*)"xtensa-ok", 9)`（可额外含一个换行或二进制字节验证显式 `len`）、调 `api->arg_view(&n)` 检查 `n` 与 `arg` 内容、返回 `host_mix(7,11) ^ (n*3)` | Python 独立算 `mix = ((7*0x45d9f3b) ^ (11+0x9e3779b9)) & 0xffffffff` 再算期望 `rc`，日志 hex 精确匹配传入字节；C++ 符号无 name-mangling 问题 |
| `export_sym` | `mod_export_data.c` | `extern uint32_t act_host_counter;` 入口返回 `act_host_counter + 1`，产生 `R_XTENSA_GLOB_DAT` | harness 提供 `exports = {{"act_host_counter", &g_host_counter(=41), 1}}`（计数=1），返回 `42` |
| `no_shdr` | `mod_host_api.elf` 字节把 `e_shnum=0, e_shoff=0` | 抹掉 section header 表后只靠 `PT_LOAD`+`PT_DYNAMIC`+`DT_RELA` 加载执行 | 与 `host_api` 完全相同的返回值和日志，证明不依赖 section header、重定位只应用一次 |
| `run_api_smoke` | `mod_basic` 调 `elfRun` | 直接验证一次性封装函数 | `ELF_OK`、`exit_code==0x12345678`、句柄已释放 |

PC 执行证据细节：Python 对以上每个正向用例额外跑一次 `qemu-xtensa -d in_asm,nochain -D <trace> <harness> <case>`，解析 harness 输出的 `exec_lo`/`exec_hi`，用正则 `^0x([0-9a-fA-F]+):` 收集 trace 地址，断言至少一个地址满足 `exec_lo <= pc < exec_hi`，并且能在 `entry` 附近看到 `entry` 指令（或直接断言 `entry_addr` 本身出现在某条 `0x<hex>:` 中——实测 `in_asm` 首行就是函数入口 `entry` 指令地址）。这比只看返回值更能证明跑的是模块机器码而非宿主桩返回值。

### 4.8 畸形 ELF 负例矩阵（≥12，本设计 25 项）

Python 解析 strip 后正向 ELF 的 `phoff / dynamic / symtab / strtab / rela` 位置（辅助函数 `elf_layout(bytes)` 用 `struct.unpack_from` 读头与 phdr/dyn，偏移见 3.3），按精确偏移做确定性变异。结构类负例基底用 `mod_basic.elf`；涉及 `DT_RELA` 的负例基底用含至少 1 条重定位的 `mod_host_api.elf`（若其重定位数为 0，构建脚本另选一个含 `.data` 指针的模块，编译时检查保证基底 `reloc_count >= 1`）。

**检查顺序铁律**：核心按“头部字段 → phdr 表整体边界 → 单段文件边界/filesz<=memsz → 单段 4B 对齐与 `p_align` 2 幂及同余 → `p_vaddr+p_memsz` 溢出 → 收集完全部 `PT_LOAD` 后检查段数/原始区间重叠与总跨度上限 → PT_DYNAMIC/tag → RELA 格式与目标范围 → 符号表 → 入口”的固定顺序短路返回。Python 变异只破坏目标检查项的约束（其余约束保持合法），确保命中精确错误码。

| 序号 | 用例名 | 干净变异方法（或指定 limit 覆盖） | 期望精确错误 |
| --- | --- | --- | --- |
| 1 | `neg_magic` | `b[0] ^= 0xFF` | `1` `ELF_ERR_BAD_MAGIC` |
| 2 | `neg_class64` | `b[4] = 2` (`ELFCLASS64`) | `2` `ELF_ERR_BAD_CLASS` |
| 3 | `neg_endian` | `b[5] = 2` (`ELFDATA2MSB`) | `3` `ELF_ERR_BAD_ENDIAN` |
| 4 | `neg_version_ident` | `b[6] = 0` | `4` `ELF_ERR_BAD_VERSION` |
| 5 | `neg_machine` | `e_machine = 62` (`EM_X86_64`) | `5` `ELF_ERR_MACHINE` |
| 6 | `neg_etype_exec` | `e_type = 2` (`ET_EXEC`)（另一断言可测 `ET_REL=1`） | `6` `ELF_ERR_ELF_TYPE` |
| 7 | `neg_phentsize` | `e_phentsize = 40` | `7` `ELF_ERR_PHDR` |
| 8 | `neg_ph_truncated` | `e_phoff = len(b) - 8`（保持 `e_phnum` 原值，使 `e_phnum > (size-phoff)/32`） | `7` `ELF_ERR_PHDR` |
| 9 | `neg_file_size_limit` | 字节不改，harness 为该用例设置 `limits.max_file_bytes = size - 1` | `9` `ELF_ERR_FILE_SIZE` |
| 10 | `neg_load_offset_oob` | 某 `PT_LOAD.p_offset = len(b) - 4`（其 `p_filesz >= 16` 不变） | `12` `ELF_ERR_SEGMENT_BOUNDS` |
| 11 | `neg_filesz_gt_memsz` | 选 `p_filesz` 较小且偏移靠后的段（或先把 `p_offset` 设为文件尾部对齐位置使其 `p_offset + p_memsz + 4 <= size` 不满足同余以外的文件约束）——更简单做法：直接把该段 `p_memsz` 改为 `p_filesz - 4`（`p_filesz >= 4`，文件边界与同余完全不变），则唯一失败项即 `p_filesz > p_memsz` | `13` `ELF_ERR_SEGMENT_SIZE` |
| 12 | `neg_load_overlap` | 原模块实测有 ≥2 个 PT_LOAD：把第 2 个 `PT_LOAD` 的完整 32B phdr 整体覆盖为第 1 个 `PT_LOAD` 的 phdr（PT_LOAD 总数不变，两份 phdr 各自的边界/对齐约束都合法） | `14` `ELF_ERR_SEGMENT_OVERLAP` |
| 13 | `neg_segment_limit` | 字节不改，harness 传自定义 `limits.max_load_segments = 1`（原模块有 2 个非空 PT_LOAD） | `15` `ELF_ERR_SEGMENT_LIMIT` |
| 14 | `neg_align_pow2` | 某非空 `PT_LOAD.p_align = 0x300`（非 2 的幂） | `16` `ELF_ERR_ALIGNMENT` |
| 15 | `neg_addr_overflow` | 某 `PT_LOAD.p_align = 4`，并设 `p_vaddr` 为 `0xfffffff0 + (p_offset & 3)`（`0xfffffff0` 本身 mod 4=0，直接设 `0xfffffff0` 且确认 `p_offset%4==0`，使 `vaddr+memsz` 32 位溢出） | `17` `ELF_ERR_ADDR_OVERFLOW` |
| 16 | `neg_memory_limit` | 字节不改，harness 传 `limits.max_image_bytes = span_bytes - 0x1000`（`span_bytes` 由 `elf_layout` 预算） | `18` `ELF_ERR_MEMORY_LIMIT` |
| 17 | `neg_interp` | 找一个非 `PT_LOAD`/`PT_DYNAMIC` 的 phdr 把 `p_type` 改为 `3`（`PT_INTERP`）；若模块没有此类多余 phdr，把 `PT_GNU_STACK`/`PT_NOTE` 项改掉即可（构建脚本 `elf_layout` 断言存在可改项） | `19` `ELF_ERR_INTERP` |
| 18 | `neg_dyn_needed` | 在 `PT_DYNAMIC` 文件区间内，把 `DT_PLTGOT`（tag=3）那一项的 `d_tag` 改为 `DT_NEEDED(1)`（值不变） | `22` `ELF_ERR_DYNAMIC_NEEDED` |
| 19 | `neg_dyn_unknown_tag` | 同样位置改 `d_tag = 0x12345678`（或另造一例把 `DT_PLTREL` 写入并设非零值） | `23` `ELF_ERR_DYNAMIC_TAG` |
| 20 | `neg_relaent` | 若动态表已有 `DT_RELAENT` 则把 `d_val` 改为 `8`；若无则把非关键项（如 `DT_RELACOUNT` 或 `DT_PLTGOT`）改为 `d_tag=9, d_val=8` | `24` `ELF_ERR_RELA_FORMAT` |
| 21 | `neg_reloc_offset` | 把第 0 条 `DT_RELA` 项的 `r_offset` 改为 `0x70000000`（不属于任何 `PT_LOAD` 虚拟区间） | `25` `ELF_ERR_RELOC_BOUNDS` |
| 22 | `neg_reloc_type` | 把第 0 条 `DT_RELA` 的 `r_info` 低 8 位改为 `20`（`R_XTENSA_SLOT0_OP`） | `26` `ELF_ERR_UNSUPPORTED_RELOC`，且 `aux == 20` |
| 23 | `neg_unexported_sym` | 用 `mod_unexported.c` 编译出的真实 ELF（引用 `missing_export_xyz`），harness 传空 `exports`（`count=0`） | `28` `ELF_ERR_SYMBOL_NOT_EXPORTED`，且 `detail.name` 含 `"missing_export_xyz"` |
| 24 | `neg_missing_entry` | 在 `.dynsym` 中找到名为 `act_module_entry` 的项，把其 `st_shndx` 改为 `0`（`SHN_UNDEF`），其余字节不动 | `29` `ELF_ERR_ENTRY_NOT_FOUND` |
| 25 | `neg_entry_in_bss` | 设 `e_entry = 0`（跳过非零 `e_entry` 校验干扰），把 `act_module_entry` 的 `st_value` 改为某个非 `PF_X` `PT_LOAD` 内 4 字节对齐的虚拟地址（且不在 `PF_X` 段文件支撑内） | `31` `ELF_ERR_ENTRY_RANGE` |

补充正向防护测试 `no_shdr_dirty_sechdr`：保持 `e_shnum/e_shoff` 合法表边界，只把某个 `SHT_RELA` section header 的 `sh_offset` 改成一个文件内其他合法偏移（不越界）——加载与执行结果必须与原版 `host_api` 完全一致，直接证明 section header 从不参与重定位（重定位不会被应用两次）。

实现纪律：`tests/test_elf_loader.py` 对每个负例显式断言 `outcome == "reject"`、`err == 表中精确数值`、`live == 0`、`canary == 1`，且未触发入口执行（harness 负例模式只调 `elfLoad`，打印的 `RESULT` 含 `outcome=reject`，`CASE_OK` 由 harness 仅在匹配内部不变量时输出；Python 断言 `CASE_OK` 出现且 `rc` 字段为 0）。负例采用固定表驱动，若实测与预期错误码不符测试直接失败，**绝不放宽成“任意非零错误码”**。

### 4.9 跑飞、越界与工具链缺失处理

1. **死循环 `mod_spin`**：Python `subprocess.Popen` 或 `subprocess.run(..., timeout=3.0)` 捕获 `subprocess.TimeoutExpired`。注意 `subprocess.run` 超时杀进程后异常对象的 `stdout` 可能是 bytes（即使 `text=True` 时部分 Python 版本也是 bytes），Python 统一做 `isinstance(s, bytes) -> decode(errors="replace")` 再查哨兵。断言：`caught_timeout == True`、合并输出中**不含** `CASE_OK` 或 `outcome=ran`。随即在全新 `qemu-xtensa` 进程跑 `basic` 断言通过。
2. **越界 `mod_oob`**：`returncode != 0`（QEMU 收到目标信号常以负信号或 `128+signal` 退出），且输出无 `CASE_OK`/`outcome=ran`。Python 打印逻辑分类 `ELF_ERR_MEMORY_FAULT`（38）作为测试报告标签，但注明“该标签由宿主 Python 根据 QEMU 信号退出映射，非模块内返回”。随后在全新 `qemu-xtensa` 进程跑 `basic` 断言通过。
3. **额外模拟器内 guard 自检 `self_guard_check`**（可选加强，不跳坏模块）：harness 通过 `mprotect` 返回值验证 guard 页已设为 `PROT_NONE`、数据页为 RWX，确认内存权限配置生效（不做自伤读访问）。
4. **缺工具链 / QEMU 不静默跳过**：`toolchain.py` 的 `find_toolchain()` 与 `find_qemu()` 在全部候选位置找不到时抛出 `RuntimeError`，消息包含：
   - 已尝试的环境变量（`XTENSA_TOOLCHAIN_DIR`、`XTENSA_GCC`、`XTENSA_GXX`、`QEMU_XTENSA`）；
   - 默认候选目录（`/opt/xtensa-esp/bin`、`PATH`、`~/.platformio/packages/toolchain-xtensa-esp-elf/bin`）；
   - 安装提示（`apt-get update && apt-get install -y qemu-user`；乐鑫工具链下载或 PlatformIO 安装 `toolchain-xtensa-esp-elf` 路径提示）。
   `run_all.py` 自身的 `try/except Exception` 会捕获并打印 `[FAIL] Xtensa ELF 加载模拟` 和 traceback，最终总结果退出码为 1（不会计为通过或跳过）。
5. **证据日志**：测试开头打印工具链版本（`xtensa-esp32s3-elf-g++ --version` 首行）、QEMU 版本（`qemu-xtensa --version` 首行）、每个被测 ELF 的 `sha256`、`e_type`、`e_machine`、大小。末尾明确打印一行：`[elftest] 真机硬件运行未覆盖（沙箱无 ESP32-S3 真机）；QEMU 防护模式：独立进程 + 墙钟超时 + PROT_NONE guard/unmapped SIGSEGV（非指令计数器/进程内 hook）`。

---

## 5. Anything UNCLEAR（假设与已关闭项汇总）

| 事项 | 结论 / 假设 |
| --- | --- |
| Unicorn vs QEMU | 已按铁证关闭：只用 `qemu-xtensa` linux-user，不写 Unicorn 适配层 |
| `DT_XTENSA_GOT_LOC_OFF/SZ`（0x70000000/1） | 架构期实测工具链默认 `-shared` 链接会输出这两个 tag；已纳入允许忽略白名单，不做 `.got.loc` 重定位 |
| 动态符号计数无 `DT_HASH` | 正常链接器输出 `DT_HASH`（实测存在）；同时给出 `strtab - symtab` 对齐差值 fallback 和严格 `max_symbols` 上限 |
| 真机 `MALLOC_CAP_EXEC` 可分配上限 | 512KB 是配置预算而非真机必保容量；分配不到即报 `ELF_ERR_ALLOC` 及请求字节数，不碰 PSRAM |
| `esp_cache_msync` 与 `uxTaskGetStackHighWaterMark` 精确头文件/单位 | 当前沙箱未缓存 `framework-arduinoespressif32` 源码，工程师在 T4 实现时对照实际 ESP-IDF 5.x 头文件确认编译与单位换算（本文给出保守默认值与核对位置） |
| 固件 `ActModuleApi` 在 harness 与固件中的行为差异 | `host_mix` 公式强制一致；`log_write` 在 harness 额外按原始字节输出 `LOG_HEX`，固件额外维护面向屏幕的 `String log_text`；核心只关心函数指针，不关心宿主日志展示 |

---

# Part B：任务分解

## 6. 依赖包与外部工具列表

本项目为现有 C++17 / Arduino PlatformIO 固件增量，**不新增 npm 包、不新增 Python pip 依赖、不引入 Unicorn**。所需外部组件如下：

```text
系统可执行程序（非 pip/npm 包）:
- qemu-xtensa@8.2.2（Ubuntu/Debian 包名 qemu-user）: Xtensa Linux 用户态 CPU 模拟器
- xtensa-esp32s3-elf-gcc / g++@13.2.0（乐鑫 Xtensa 交叉工具链）: 编译 harness、加载核心与测试/示例模块
- xtensa-esp32s3-elf-strip / readelf / objdump / nm: 同工具链自带，裁剪模块与检查 ELF
- Python 3 标准库（os, sys, re, struct, hashlib, shutil, subprocess, tempfile, pathlib）: 测试驱动与变异生成，无需 pyelftools

既有 PlatformIO 依赖（保持不变，platformio.ini 不修改）:
- espressif32 平台 / Arduino 框架（目标 env: esp32s3）
- adafruit/Adafruit GFX Library@^1.11.11
```

## 7. 有序任务列表（T1..T5，符合 ≤5 任务、每任务 ≥3 文件、首任务基础设施）

> 分工提示：T3 与 T4 文件集合完全不相交，在 T2 完成后可并行实现；T5 最后收口固件 UI 入口与全量回归。所有任务共同遵守第 8 节“共享知识”。

### T1 — 项目基础设施：公共 C ABI、工具链探测与模块构建预设

- **Task ID**: T1
- **Priority**: P0
- **Dependencies**: 无
- **Source Files**:
  - `include/act_module_api.h`（新建）
  - `tests/elf/toolchain.py`（新建）
  - `examples/elf_module/hello.c`（新建）
  - `examples/elf_module/build.sh`（新建）
- **内容**:
  1. 实现 3.1 的 `act_module_api.h`（C/C++ 双兼容、`struct_size`/`abi_version` 首位、`log_write`/`host_mix`/`arg_view` 固定顺序、`ACT_MODULE_ENTRY` 仅含 visibility 属性）。
  2. 实现 `toolchain.py`：支持 `XTENSA_TOOLCHAIN_DIR` 与 `XTENSA_GCC`（据此推导同目录 `g++/strip/readelf/objdump/nm`，允许 `XTENSA_GXX` 单独覆盖）覆盖，回退探测 `/opt/xtensa-esp/bin` → `shutil.which`（PATH）→ `~/.platformio/packages/toolchain-xtensa-esp-elf/bin`；`QEMU_XTENSA` 覆盖 + `shutil.which("qemu-xtensa")`。找不到时抛带安装指引的 `RuntimeError`。导出 `module_cflags(is_cxx)`、`module_ldflags()`、`harness_ldflags()`、`strip_args()` 常量函数。
  3. `hello.c` 用 `log_write` 和 `host_mix` 演示模块写法（注释写明禁止外部未定义函数、C++ 需 `extern "C"` 和 `-fno-exceptions -fno-rtti`）；`build.sh` 支持 `OUT_DIR` 参数，调探测到的 gcc/strip 编译示例模块并打印 `readelf -h -r -d` 摘要。产物默认写 `.pio/elf-examples/`。
  4. 确认现有 `platformio.ini` 无需修改（已有 `-std=gnu++17`，PlatformIO 默认递归编译 `src/` 并包含 `include/`）。
- **验收标准**:
  - `bash examples/elf_module/build.sh` 在缺省环境下成功生成 `hello.elf`，`readelf -h` 为 `ELF32 / LSB / EXEC? 否，DYN (Shared object file) / Xtensa (94)`，`.dynsym` 含 `act_module_entry`，`readelf -r` 含 `R_XTENSA_RELATIVE`，`readelf -d` 无 `DT_NEEDED`。
  - `python3 -c "import sys; sys.path.insert(0,'tests/elf'); import toolchain; print(toolchain.find_toolchain(), toolchain.find_qemu())"` 正常返回路径；把 `PATH` 置空并设错误 `XTENSA_TOOLCHAIN_DIR` 时能抛出含安装指引的清晰错误。

### T2 — 纯 C++17 ELF 加载核心（格式头、接口与实现）

- **Task ID**: T2
- **Priority**: P0
- **Dependencies**: T1
- **Source Files**:
  - `src/elf_format.h`（新建）
  - `src/elf_loader.h`（新建）
  - `src/elf_loader.cpp`（新建）
- **内容**:
  1. 实现 `src/elf_format.h` 常量与 packed 磁盘结构 + `static_assert`，实现 `elf_loader.h` 全部类型、枚举、`elfErrorName/elfErrorText/elfDefaultLimits/elfClearDetail` 及 3.4 代码块给出的 5 个核心加载函数（`elfInspect/elfLoad/elfCallEntry/elfUnload/elfRun`，签名与默认参数 `ElfErrorDetail* detail = nullptr` 严格照抄 3.4，不得另造签名）。
  2. `elf_loader.cpp` 不使用 Arduino、`String`、`stdio.h`/`snprintf`、`malloc` 全局函数、异常、RTTI、全局可变状态或 C++ 静态构造函数；文件读取全部通过边界检查后的 `read_le16/read_le32` 或 `memcpy` 到对齐局部结构。
  3. 按 3.5 实现 `elfInspect` 与 `elfLoad` 共享的结构校验函数（避免 inspect 与 load 规则漂移）：检查顺序严格为文件头 → phdr 表边界 → 单段边界/尺寸/对齐同余 → 地址溢出与跨度上限 → 原始 PT_LOAD 重叠 → PT_DYNAMIC/tag 白名单与 `DT_RELA` 范围 → `.dynsym`/`dynstr`/`DT_HASH` 边界与符号字符串 NUL 检查 → 入口存在性/类型/文件支撑可执行段校验。
  4. `elfLoad` 调 `alloc_exec`（16/64 对齐）并检查对齐 → 整跨度清零 → PT_LOAD 拷贝与 `.bss` 清零 → 仅按 `DT_RELA` 应用白名单重定位（type 0/3/5 精确公式；type 5 用 `*P = load_bias + *P`，写前查 `r_offset` 在 PT_LOAD `memsz` 内且运行时地址 4B 对齐）→ 解析入口运行地址 → `prepare_exec`。任何中途失败都经统一清理标签调用一次 `free_exec` 并清零句柄。
  5. `elfCallEntry` 检查句柄、API 版本/`struct_size`、`arg_len`、栈余量回调、入口地址落在句柄 `[exec_lo, exec_hi)` 内且 4B 对齐，然后用 `reinterpret_cast` 函数指针调用并写 `*out_exit_code`。`elfRun` 包装完整流程并记录卸载前诊断字段。
- **验收标准**:
  - 用 `xtensa-esp32s3-elf-g++ -std=gnu++17 -O2 -fno-exceptions -fno-rtti -fno-builtin -nostdlib -c src/elf_loader.cpp` 独立交叉编译通过，无 warning 级未定义 libc 依赖（`nm -u` 目标文件若有 `memcpy/memset` 由 harness 提供，可由 `-ffreestanding` 控制）。
  - 核心代码 grep 不到 `Arduino.h`、`String`、`Serial`、`snprintf`、`malloc(`、`<elf.h>`。
  - 所有 5 个 API 均在 `namespace actelf` 下，错误码与 `elfErrorName` 一一对应且非 0 错误值互不重复。

### T3 — Xtensa QEMU 测试 harness、测试 ELF 矩阵与 `run_all.py` 接入

- **Task ID**: T3
- **Priority**: P0
- **Dependencies**: T2（间接依赖 T1 工具链预设）
- **Source Files**:
  - `tests/elf/xtensa_runtime.S`（新建）
  - `tests/elf/harness_main.cpp`（新建）
  - `tests/elf/modules/mod_basic.c`（新建）
  - `tests/elf/modules/mod_globals.c`（新建）
  - `tests/elf/modules/mod_host_api.cpp`（新建）
  - `tests/elf/modules/mod_export_data.c`（新建）
  - `tests/elf/modules/mod_unexported.c`（新建）
  - `tests/elf/modules/mod_spin.c`（新建）
  - `tests/elf/modules/mod_oob.c`（新建）
  - `tests/test_elf_loader.py`（新建）
  - `tests/run_all.py`（修改：只加 import 与第 9 组）
- **内容**:
  1. 按 4.4 写 `.S`（`_start` 从初始栈取 argc/argv，无 `entry/retw`；4 个 syscall 包装 `entry a1,32`/`retw.n` 配对，参数从 `a2,a3,a4` 搬到 `a6,a3,a4`，`.align 4` 防 unaligned entry）。按 4.5 写 harness（freestanding 内存函数、16 个固定槽位 brk 分配器、guard PROT_NONE、128B `0xA5` redzone、计数与泄漏检查、`ActModuleApi` 回调与 `LOG_HEX`、`list`/单用例/`all` 三种模式、协议行输出）。
  2. 写 9 个测试模块源码并用 T1 预设编译、strip；`test_elf_loader.py` 编译 `src/elf_loader.cpp` 同一核心文件进静态 harness，`nm -u harness` 断言零未定义符号；生成含全部正例/变异负例字节与 sha256 的 `cases_blob.h` 放在 `.pio/elf-tests/generated/`。
  3. 实现 4.7 的正向断言（含 `host_api` 的精确日志 hex 和 `host_mix` 独立算值、`export_sym` 的 GLOB_DAT 导出解析、`repeat_globals` 两次加载状态恢复、`no_shdr` 不依赖 section 表、`run_api_smoke` 一次性接口），并对每个正例用 `qemu-xtensa -d in_asm,nochain -D ...` 证明有翻译执行块地址落在 `[exec_lo, exec_hi)` 内（校验 `exec_lo <= entry < exec_hi`）。
  4. 实现 4.8 的 25 个负例表（≥12 达标）：逐用例独立 `qemu-xtensa` 进程（timeout ≤ 5s），断言精确错误码、未导出符号名包含关系、`live==0`、`canary==1`；并完成 4.8 的 `no_shdr_dirty_sechdr` 测试证明非权威 section 头被忽略、重定位只应用一次（`no_shdr` 与精确返回值断言配合覆盖不重复加基址）。
  5. 实现 4.9 的 `mod_spin`（`timeout=3.0` 捕获 `TimeoutExpired`、无完成标记）与 `mod_oob`（非零/信号退出、无完成标记）测试，二者之后各自立刻在全新 qemu 进程运行 `basic` 断言通过。打印工具链版本、QEMU 版本、ELF sha256/e_type/e_machine、墙钟预算模式与“真机未覆盖”声明。缺工具/QEMU 时抛错不 skip。
  6. `tests/run_all.py` 增加第 9 组 `"Xtensa ELF 加载模拟"`，原 8 组顺序与函数列表不变。
- **验收标准**:
  - 单独运行 `python3 tests/test_elf_loader.py` 退出码 0，控制台显示所有正负用例通过、重载恢复通过、PC 范围 trace 证据命中、跑飞超时与越界信号按预期捕获且随后 `basic` 均通过；git `status --short` 不出现 `.pio/elf-tests/` 未跟踪文件。
  - 在临时篡改模拟缺工具环境（如把 `XTENSA_TOOLCHAIN_DIR` 指向不存在目录且临时改回退顺序测试或直接调用探测函数断言）能确认缺依赖抛 `RuntimeError` 而非 skip。
  - `python3 tests/run_all.py` 中前 8 组继续通过。

### T4 — 固件平台外壳、`.elf` 扫描展示与 `module.h` 注释同步

- **Task ID**: T4
- **Priority**: P0（固件集成）/ P1（扫描展示，按 PRD 分级但本任务交付）
- **Dependencies**: T2（与 T3 可并行；联调运行 QEMU 测试则与 T3 汇合）
- **Source Files**:
  - `src/module_elf.h`（新建）
  - `src/module_elf.cpp`（新建）
  - `src/module.h`（修改）
  - `src/module.cpp`（修改）
- **内容**:
  1. 按 3.8 实现 `module_elf.h/.cpp`：SD 文件大小与完整读取、应用层 `/sdcard` 前缀归一化后 `SD_MMC.open`、`elfInspect` 预检；`elfModuleRunFile` 用两阶段 `elfLoad → 释放文件缓冲 → elfCallEntry → elfUnload`，`s_running` 防重入，完整释放文件缓冲和模块块。
  2. 固件 `alloc_exec/free_exec` 用 `<esp_heap_caps.h>` 的 `heap_caps_malloc(size + 80, MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC)`（含 64B 对齐与 16B 原指针私有头，绝不回退 PSRAM）；`prepare_exec` 按 IDF 版本调 `esp_cache_msync`（或低版本 `Cache_WriteBack_Addr`）并检查返回码；`stack_free_bytes` 按实际头文件单位返回任务栈可用字节。
  3. 实现固件 `ActModuleApi` 三个回调（512B 静态日志上限 + `log_truncated` 标志、`host_mix` 固定公式、`arg_view`），填充 `struct_size=sizeof(ActModuleApi)`、`abi_version=ACT_MODULE_API_VERSION`；默认导出符号表 `exports` 为空。
  4. `module.h` 更新注释为真实能力（`.bin kind=1` 仅清单校验展示不执行；裸 Xtensa ELF32 `.elf` 支持经 ELF 加载器一次性执行且必须用户显式确认；无 MMU 下仅适合受信模块），`ActModuleInfo` 尾部追加字段；`module.h` 保留 `ACT_MODULE_MAGIC`/`ACT_MODULE_ABI`。
  5. `module.cpp` 保留 `moduleVerify`、`0xEDB88320U` CRC32 逻辑与 `.bin` 扫描完全不变；`modulesScan()` 在剩余容量内对 `.elf` 文件名（大小写不敏感 `.elf`）创建条目：`hdr` 全零、`format=ACT_MODULE_FORMAT_ELF(1)`、`path` 存 `/.act.data/modules/<name>` 应用层路径（`ACT_DIR` 拼路径）、调 `elfModuleInspectFile` 填 `verified/fileSize/note`（错误时 `note` 为简短原因）、`note` 强制 NUL 结尾，日志前缀 `[module]`。绝不执行任何 ELF。
- **验收标准**:
  - `python3 tests/test_intent.py`（含 `test_module_abi`）与 `python3 -c "import tests.test_static"` 或直接 `python3 tests/run_all.py` 中原“静态一致性”组通过（在 T5 未改 apps 时也应全过）。
  - `module.cpp` 中 `.elf` 分支不调用 `elfModuleRunFile` 或 `elfCallEntry`（grep 检查只在 `module_elf.cpp`/`elf_runner.cpp` 出现运行调用）。
  - `src/module_elf.cpp` 中 `MALLOC_CAP_EXEC` 与 `MALLOC_CAP_INTERNAL` 同时出现，不存在把模块代码分配给 `MALLOC_CAP_SPIRAM` 的分支。
  - 如环境可获取 Arduino framework 包，执行 `pio run -e esp32s3` 编译通过；若沙箱离线缺 `framework-arduinoespressif32`，工程师在 PR/交付说明中如实记录该命令未运行原因，不得伪称真机固件编译通过（核心交叉编译与 QEMU 测试不受影响）。

### T5 — ELF 确认/运行页 Activity、设置与文件管理分流集成、全量回归

- **Task ID**: T5
- **Priority**: P1（用户可见入口整合；P0 核心回归守门）
- **Dependencies**: T3, T4
- **Source Files**:
  - `src/elf_runner.cpp`（新建）
  - `src/apps.h`（修改）
  - `src/registry.cpp`（修改）
  - `src/apps_files.cpp`（修改）
  - `src/apps_net.cpp`（修改）
- **内容**:
  1. 实现 `elfRunnerApp`（`App` 结构：`name="elfrun"`，实现 `create/destroy/draw/event/onIntent`，`tickMs=0`，`tickMs` 非必需轮询；`resume/pause/onResult` 置空）。三种页面状态：ELF 列表（空 `intent.data`）、详情+校验状态、结果摘要。UI 遵循 200×200 约束，用 `uiPageHeader(c, "原生模块")` 和现有 `txtDraw`/`uiFooterHint`/`ComponentPanel` 或满足 `uiOutlined` 尺寸约束的按钮；不引入跨 App 全局变量。
  2. 详情页展示文件名（取路径最后一个 `/` 后字符串）、大小、校验结果或错误原因、`"一次性运行"` 提示与 `"未签名代码，仅限受信来源"` 警示。首次确认置 `confirm_armed=true` 并显示二次确认文案；第二次确认才调用 `elfModuleRunFile`，运行期间保持同步短调用，返回后展示 `ok`、退出码或错误码名称/中文摘要、耗时和 `log_text`（用 `txtEllipsize` 防超宽）。结果页 `BACK` 调 `mgr.finish(IntentResult(0, ok, summary.message))`；未运行详情页 `BACK` 返回 `false` 走默认取消回传。绝不自动执行。
  3. `apps.h` 加 `extern const App elfRunnerApp;`；`registry.cpp` 在 `AppRegistry::init()` 加 `add({"elfrun", "原生模块", &elfRunnerApp, IC_BOLT, 24, false, false});`。
  4. `apps_files.cpp`：加 `isElf`；`filesSendIntent` 首分支把 `.elf` 发往 `Intent(IA_OPEN, "elfrun", full)`；`filesRunAction` 的 `idx==0` 增加 `isElf` 分支走 `filesSendIntent`；`filesOnIntent` 的 `IA_EDIT` 分支开头若 `isElf(intent.data)` 则 `mgr.startActivity(Intent(IA_OPEN, "elfrun", intent.data))` 后 `return`，避免 ELF 被读成文本进软键盘。其他文件类型路径与 `.mp3` 逻辑完全不动。
  5. `apps_net.cpp`：`kSetCount` 改 15，`kSetItems` 末尾加 `"原生模块"`，`setActivate` 加 `case 14: s->msg = ""; mgr.startActivity(Intent(IA_OPEN, "elfrun")); break;`。`switch` 中 `case 13` 的 OTA 逻辑、`"SD 卡升级固件"`、底部 `"模块%d"` 字符串不动。注意 `SetState.btns` 是 `ST_VIS(9)` 固定大小，`setSync` 按 `first+i` 渲染 9 个可见项，因此 `kSetCount=15` 不会数组越界（工程师确认 `kSetCount - ST_VIS` 滚动边界计算自动适配）。
- **验收标准**:
  - `python3 tests/run_all.py` 退出码 0，输出 `结果: 9/9 通过`（原 8 组 + 新 `"Xtensa ELF 加载模拟"` 全过，无 skip）。
  - 源码检查：`intent.h` 的 `IntentAction` 数值未变；`apps_launcher.cpp` 未改；`AppRegistry` 无模块动态注册，只有内置 `elfrun` 一次注册；`modulesScan()` 路径无任何执行调用。
  - 文件打开路径审查：`.elf` 无论从列表点按、操作菜单“打开/编辑”还是外部 `IA_EDIT` 进入，都只到 `elfrun` 确认页，不会进入 `sdReadText`/文本编辑分支。
  - 文档/测试输出包含“真机硬件运行未覆盖”诚实标注。

## 8. 共享知识（跨文件实现约定）

1. **命名空间与链接**：
   - 加载核心放 `namespace actelf`；内部线格式常量放 `namespace actelf::wire`。核心类外函数都是普通 C++ 链接（harness 和固件 `.cpp` 都是 C++ 编译同一头文件，名字修饰一致）。
   - 只有 `ActModuleApi` 内函数指针与 `act_module_entry` 是 **C ABI**；模块的 `act_module_entry` 必须 `extern "C"` + `__attribute__((visibility("default")))`。harness 的 `harness_main`、syscall 包装函数声明均加 `extern "C"` 与 `.S` 全局符号名一致（不加下划线前缀，Xtensa ELF 符号无 underscore 前缀，实测符号名为 `act_module_entry`）。
2. **整数与溢出规范**：所有文件偏移/长度加法先检查 `a <= size && b <= size - a`；乘法先查 `b <= UINT32_MAX / a`；`align_up(v, 0x1000)` 先查 `v <= 0xfffff000u`。核心少用 64 位除法（链接 `-lgcc` 虽已备，能不用更精简）。
3. **packed 与非对齐访问铁律**：`__attribute__((packed))` 仅用于 `src/elf_format.h` 中 `*Disk` 类型；严禁拿 `data + offset` 直接强转成 `*Disk*` 并访问字段。读 16/32 位用字节拼装或 `memcpy` 到对齐的非 packed 本地结构。运行时重定位写地址必须验证 4 字节对齐后再做 32 位写。
4. **错误码与字符串规范**：核心错误返回 `actelf::ElfError`，`ELF_OK=0`，失败为非零枚举值；`elfErrorName`/`elfErrorText` 只返回静态字符串字面量；可变符号名放进调用方传入的 `ElfErrorDetail.name[64]`（有界拷贝 + 强制最后字节置 0）。核心不打印日志（避免 `Serial` 依赖），由外壳统一用日志前缀 **`[elf]`**（串口 `Serial.printf`），Python 测试日志前缀 **`[elftest]`**，harness 协议行前缀固定 `INFO / ELF_INFO / LOG_HEX / RESULT / CASE_OK`。
5. **canary 与泄漏计数约定**：
   - 跟踪分配器在 `[block_base-64, block_base)` 和 `[block_base+size, block_base+size+64)` 填 **`0xA5`**，任何 `free_exec` 和用例结束检查都必须确认这 128 字节未变，置 `canary_ok`。
   - 外层 guard 页（低 1 页、高 1 页）必须 `mprotect(..., PROT_NONE=0)`，仅中间数据页 `mprotect(..., 7)`。
   - 计数器约定：`live_blocks` 每成功 alloc +1、每次合法 free -1；一个测试用例结束后必须回到用例开始前的基线值（顺序单用例基线为 0），且该用例内 `alloc_calls_delta == free_calls_delta`。负例若分配前拒绝则 `alloc_delta == free_delta == 0` 也合法，总之差值相等且 `live==0` 即证明零泄漏。
6. **测试确定性与非静默跳过**：
   - 所有用例独立子进程运行（单用例默认 `timeout=5s`，死循环专项 `timeout=3s`），不依赖网络、不依赖 SD 卡、不依赖 `sleep`；随机数一律不用（负例变异是确定性的字节补丁）。
   - 测试结果比对精确数值与精确错误枚举值，不做模糊 `assert err != 0`（符号未导出例外地附加精确名称子串检查）。
   - 正向 PC trace 使用 QEMU `-d in_asm,nochain`，trace 文件每用例独立命名于 `.pio/elf-tests/traces/`。
   - 工具链或 QEMU 缺失必须失败（非零退出码），不得 `pytest.skip`、不得 `return` 假装通过、不得在 `run_all.py` 中 try 吞掉。
7. **源码静态检查避险清单**：不在 `src/*.h/.cpp` 注释或字符串中写入 `test_no_global_coupling` 禁止的旧全局变量名；避免 `'{'`/`'}'` 字符常量破坏 `test_brace_balance`；UI 常量框遵守 200×200 与最小 40×20；`apps.h` 新 `App` 必须同步 `registry.cpp`；`ActModuleHeader` 字段和 `ACT_MODULE_MAGIC/ABI` 不动。

## 9. 任务依赖图

```mermaid
graph TD
    T1["T1 基础设施: ActModuleApi ABI + 工具链探测 + 构建预设"] --> T2["T2 纯 C++17 ELF 加载核心 (src/elf_loader.*, elf_format.h)"]
    T2 --> T3["T3 Xtensa QEMU harness + 正负例矩阵 + run_all 第9组"]
    T2 --> T4["T4 固件 module_elf 外壳 + 扫描只读展示 + module.h 注释"]
    T3 --> T5["T5 elf_runner 确认页 + files/settings 分流 + 9/9 全量回归"]
    T4 --> T5
```

## 10. 风险与诚实边界（必须在验收报告保留）

1. **真机无 MMU，安全边界只对受信模块有效**：ESP32-S3 无内存隔离。一旦 `elfCallEntry` 跳入模块，模块可写任意物理映射地址、破坏固件全局变量、关闭中断死循环或触发看门狗复位。加载器的边界检查只能保证**加载与重定位阶段**不越界写块外内存，不能保证模块运行期自律。P0 防护 = 不签名白名单（受信来源约定）+ 扫描绝不自动执行 + UI 显式二次确认 + 栈水位门禁 + 一次性短任务。任何真机“超时自动重启”都不是安全恢复。
2. **PSRAM 不可执行与 IRAM 容量限制**：ESP32-S3 的 Octal PSRAM 不可直接取指。模块代码+数据合并跨度强制从 `MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC` 分配；容量不足返回 `ELF_ERR_ALLOC` 并打印所需字节数，**绝不降级到 PSRAM 执行**。同时由于代码+`.data` 同处一块连续内存，P0 无法对 RX 代码页做严格 W^X 分离（最大内存利用率让位于单次连续分配与段偏移简单性），重定位写入在跳转前完成。
3. **真机 cache 一致性**：写完可执行 RAM 必须做 cache 同步（`esp_cache_msync` writeback + invalidate 或对应 ROM API）。模拟器无 cache 层级，`prepare_exec` 在 QEMU 中只验证页权限 `mprotect`；真机 cache 行为需实物板验证，本设计提供适配回调与版本分支但不声称已验证真机效果。
4. **Windowed ABI 栈与重入**：Xtensa `entry/call8/retw` 依赖窗口寄存器与栈帧 linkage。P0 不手工换栈；在现有任务栈上同步调用。固件默认主循环栈为 24KB（`platformio.ini` 中 `ARDUINO_LOOP_STACK_SIZE=24576`），运行前要求剩余栈 ≥12KB；若未来从其他小栈任务调用 `elfModuleRunFile`，可能被 `ELF_ERR_STACK_BUDGET` 拒绝（这是保护性拒绝，不是 bug）。`log_write` 等回调用宿主静态上下文，外壳用 `s_running` 禁止重入。
5. **重定位支持白名单窄而明确**：P0 仅支持 `R_XTENSA_NONE(0)`（空操作）、`R_XTENSA_GLOB_DAT(3)`（显式导出表或已定义符号解析，`S + r_addend`）、`R_XTENSA_RELATIVE(5)`（`*P = load_bias + *P`，要求 `sym=0, addend=0`）。不支持 `R_XTENSA_32(1)`、PLT/JMP_SLOT 惰性绑定、`SLOT0_OP` 等指令级重定位，一律 `ELF_ERR_UNSUPPORTED_RELOC` 拒绝。因此模块必须使用固定 PIC 编译预设，禁止未定义外部函数、禁止 `DT_NEEDED`、禁止 `.init_array` 构造函数。更换 GCC 版本后若出现新重定位类型，必须先实测并在设计中显式扩充白名单，不得静默跳过。
6. **模拟器“强防护”的诚实定义**：QEMU linux-user 能可靠中止单进程内的非法内存访问与跑飞指令（进程级隔离），但墙钟超时是**时间预算**不是精确退休指令数；异常发生后该 QEMU 子进程被杀死/崩溃，**不能在原进程内恢复执行**，后续验证靠全新 QEMU 子进程完成。这与 PRD 早期设想的 Unicorn hook 内恢复不同，验收措辞必须使用本文口径。
7. **真机未实测声明**：本沙箱无 ESP32-S3 开发板，所有机器码证据来自交叉编译 + QEMU `qemu-xtensa`；**真机硬件运行未覆盖（SD_MMC 实卡读取、`MALLOC_CAP_EXEC` 堆碎片、IRAM cache 同步、FreeRTOS 栈水位单位与实体屏幕交互均未在真机实测）**。
8. **PlatformIO Arduino framework 离线构建限制**：当前沙箱 `/root/.platformio/packages` 为空（仅 `espressif32` 平台元数据存在，`framework-arduinoespressif32` 头文件未缓存），因此 T4/T5 的完整固件编译验证需要 framework 包就绪后执行 `pio run -e esp32s3`；而 T3 的 Xtensa QEMU 测试只依赖 `/opt/xtensa-esp` freestanding 工具链，离线可跑，保证 `tests/run_all.py` 的验证不依赖 Arduino framework 下载。

---

## 附录：与 PRD 验收指标的对应核对表

| PRD 验收指标 | 本设计落点 |
| --- | --- |
| `run_all.py` 原 8 组不退化，新增 1 组达 9/9 | T3 修改 `TESTS` 追加第 9 组；T5 全量回归验收 |
| ≥3 个真实交叉编译正向 ELF（返回值、全局变量、宿主 API） | `basic`、`globals`、`host_api`（C++）、`export_sym` 共 4 个独立 ELF + `repeat_globals`/`no_shdr`/`run_api_smoke`；`in_asm` trace 验证 PC 在模块可执行段 |
| ≥12 个畸形负例（含格式/段/重定位/未导出符号/PT_INTERP/DT_NEEDED/缺入口） | 25 个精确错误码负例（4.8 表），全部断言 canary 不变、`live==0`、不跳入坏入口 |
| 死循环中止 + 写未映射地址中止 + 后续正向仍成功 | `mod_spin`（TimeoutExpired ≤3s）与 `mod_oob`（SIGSEGV），各自后在新 `qemu-xtensa` 进程跑 `basic` 通过 |
| 日志含工具链/模拟器版本、ELF sha256 与 `e_machine/e_type` | 4.9 第 5 条强制打印；报告明确写“真机硬件运行未覆盖” |
