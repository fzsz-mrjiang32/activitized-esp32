# Xtensa ELF 原生模块加载执行器 — 简单增量 PRD

- 作者：许清楚（Xu）
- 项目：`fzsz-mrjiang32/activitized-esp32`（本地 `/workspace/activitized-esp32`）
- 档位：简单增量 PRD（本文只定义需求与验收，不包含业务代码实现）
- Language：简体中文；固件语言 C++17（Arduino / PlatformIO，env `esp32s3`）
- Project Name：`xtensa_elf_loader`
- 原始需求复述：克隆仓库并继续开发，"看看能不能整个 elf 执行器，并使用模拟器进行模拟"。

## 1. 问题陈述与产品目标

### 1.1 现状与问题

- 硬件为 ESP32-S3（Xtensa LX7、小端、无 MMU），8MB Flash + 8MB Octal PSRAM；内部 SRAM 的部分区域可执行，**PSRAM 不可直接取指执行**。
- 现有 `.bin` 模块采用 `ActModuleHeader`（magic `"ACTM"`、`abiVersion=1`、尺寸、CRC32 等），`kind=1` 原生模块目前**只校验和展示，不执行**（`src/module.h` 注释明确说明）。
- 现有 `modulesScan()` 用 POSIX 扫描 `String(ACT_FS_ROOT) + "/modules"`，即 `/sdcard/.act.data/modules`；`SD_MMC` 接口则用应用层路径 `/.act.data/modules/`（`SD_MMC` 自动补 `/sdcard` 前缀），二者指向同一目录。扫描仅收 `.bin`，上限 `ACT_MODULE_MAX=16`。
- 目标不是实现通用 Linux `dlopen`，而是在明确信任边界内增加一条**可校验、可拒绝、可在 Xtensa CPU 模拟器中实测机器码**的原生模块执行链路。

### 1.2 Product Goals（3 个正交目标）

1. **能执行**：支持受信外部 C/C++ 代码交叉编译出的 Xtensa ELF32 模块完成加载、重定位、显式符号解析和入口调用，返回结果并释放内存。
2. **可防护、可诊断**：对畸形/越界/不支持依赖的 ELF 在跳转前拒绝并给出可读错误；模拟器内对跑飞指令和非法内存访问可中止。
3. **可真实验证**：用真实 `xtensa-esp32s3-elf-g++` 生成 ELF，在 Xtensa CPU 模拟器中执行其 Xtensa 机器码（不以 Python 假执行替代），并纳入 `tests/run_all.py`。

### 1.3 与现有系统的关系（不破坏兼容）

- **P0 不改 `.bin` 契约**：`moduleVerify()`、`ActModuleHeader`、CRC32、`kind=0/1` 行为保持兼容；`test_intent.py::test_module_abi` 继续通过。
- ELF 作为新格式独立校验（建议新增 `elfModuleVerify` / `elfModuleRun`，或按扩展名分发），不伪造 ACTM 头或 CRC。
- **扫描绝不自动执行 `.elf`**：扫描/列表只校验与展示；执行必须由测试入口或用户在 UI 上显式触发并确认。

## 2. User Stories

1. As a 模块开发者，I want 用文档给出的编译/链接参数把 freestanding C/C++ 编译成 Xtensa ELF32 模块并导出 `act_module_entry`，so that 不必重刷固件即可分发扩展逻辑。
2. As a 模块开发者，I want 模块只能调用固件显式导出的版本化 C API 符号表（日志、宿主计算/绘图回调等），so that 不依赖固件未导出的内部符号，也不因 `String`/STL 布局差异崩溃。
3. As a 设备用户，I want 把 `.elf` 放入 `/.act.data/modules/`（SD 卡 POSIX 路径 `/sdcard/.act.data/modules/`）后由系统先校验、确认后再运行并看到返回结果或具体错误，so that 坏文件不会静默变砖或被当成文本打开。
4. As a 测试/维护者，I want 一键测试在 x86 宿主机上启动 Xtensa CPU 模拟器真实执行测试 ELF 机器码并断言宿主调用、全局变量和返回值，so that ELF 加载逻辑有真实指令级证据。
5. As a 测试/维护者，I want 截断、越界、未知重定位、未定义符号和死循环 ELF 被拒绝或被预算中止且内存无越界写入，so that 失败可控、错误可读。

## 3. 技术规范与需求池

### 3.1 模块形态与入口约定（默认建议）

- **文件格式**：裸 Xtensa ELF32（`.elf` 后缀），不套 ACTM 头；开发者自行确保来源可信（P0 无数字签名强制要求）。
- **P0 执行语义：一次性函数调用（run-to-completion）**，不做长期驻留 Activity：

  ```text
  int32_t act_module_entry(const ActModuleApi* api, const char* arg, uint32_t arg_len)
  ```

  （参数签名可由架构师微调，但必须固定为纯 C ABI、定宽整数、显式长度；`main` 仅作 P1/P2 可选兼容入口，优先级低于约定符号 `act_module_entry`。）
- 模块编译基线：`-nostdlib` / freestanding、关闭异常与 RTTI（`-fno-exceptions -fno-rtti`），不依赖 C++ 全局构造函数/析构函数；POD 全局变量可正常 `.data` 初始化与 `.bss` 清零。编译 ABI（windowed / `call0`）、`-mlongcalls` 等以架构师实测为准并在构建脚本固定。
- **加载生命周期**：分配可执行段内存与数据段内存 → 拷贝 `PT_LOAD` → 应用重定位与符号解析 → 校验入口在可执行映射内 → 用宿主分配并对齐的内部栈调用入口 → 拷贝返回值/日志/输出 → 释放模块代码与数据内存。**P0 调用结束后模块内全局变量不跨次保留**（再次加载即重新初始化，可作为测试断言）。
- 加载总量默认上限：单 ELF 文件 ≤ 1MB，`PT_LOAD` 段数 ≤ 16，模块可执行+可写内存默认 ≤ 512KB（均可配置，超限报可读错误）。

### 3.2 导出 API 与 ABI 边界

- 固件维护显式导出表 `{name, address, min_api_version}`，**只解析表中符号**，拒绝其他未定义符号；不支持从固件 ELF 全表动态导出。
- `ActModuleApi` 首字段含 `struct_size`、`abi_version`，只允许纯 C 指针与标量参数，禁止跨边界传 `String`/`std::vector`/`Canvas&` C++ 对象布局。
- P0 最小导出：`log_write(ptr,len)`（写入有长度上限的日志缓冲）+ 至少一个可验证返回值的宿主函数（如 `host_mix(u32,u32)`）+ 获取参数缓冲只读视图。绘图（`drawPixel`/`fillRect` 等窄回调，内部做坐标裁剪）放 P1。

### 3.3 需求池（Requirements Pool）

#### P0（Must have — 本期必须交付）

1. **ELF32 严格校验与安全映射（不执行坏文件）**
   - 校验：`e_ident` magic、`ELFCLASS32`、`ELFDATA2LSB`（小端）、`EV_CURRENT`、`e_machine == EM_XTENSA`（94）、受支持的 `e_type`（默认 `ET_DYN`；`ET_EXEC` 仅在其地址落入加载器专用 arena 且不冲突时接受，否则拒绝）。
   - 用 `e_phoff/e_phnum/e_phentsize` 遍历程序头并校验 `e_phentsize`、偏移/数量/乘法溢出；不依赖 section header 执行（若存在也需边界合法）。
   - 所有 `PT_LOAD` 校验 `p_offset + p_filesz <= file_size`、`p_filesz <= p_memsz`、`p_align` 为 2 的幂且满足同余约束、地址加法无 32 位溢出、段不重叠（除非架构师明确实现合并规则）、总映射尺寸不超预算、映射落在分配的加载 arena 内；`.bss` 尾部清零。
   - 明确拒绝 `PT_INTERP`、`DT_NEEDED`（动态库依赖）、未知/不支持动态标签；段标志映射到执行或读写用途，**绝不把代码段放进 PSRAM 后跳转**。
   - 可执行内存用内部可执行 RAM（如 `MALLOC_CAP_EXEC | MALLOC_CAP_INTERNAL` 对应能力，架构师核实具体 heap_caps 分配器）；数据/栈放合法内部或数据 RAM；满足 Xtensa 4 字节字面量/指令对齐，写完代码后执行必要的缓存同步（API 由架构师核实）。
2. **最小必要重定位与符号解析**
   - 支持重定位表（`SHT_REL` / `SHT_RELA` 以真实模块 `readelf` 结果为准）严格在文件与映射范围内；每条 `r_offset` 必须落在已分配可写/可重定位段内，禁止写到任意地址。
   - 重定位类型以实际编译出的测试模块为准，至少覆盖验证用例所需类型（预期含 `R_XTENSA_32` 等绝对/地址类重定位，具体集合由架构师实测确认）；遇未知类型返回带类型码与重定位序号的错误，不猜测跳过。
   - 未定义符号仅查显式导出 API 表；找到但地址为空、符号表/字符串表越界或字符串无 NUL 终止均拒绝。GOT/PLT 相关处理与是否可用由架构师结合链接参数实测确认。
3. **受控入口调用与 P0 卸载语义**
   - 入口优先级：导出符号 `act_module_entry`（必须 `STT_FUNC` 或有效代码地址，且地址位于本次加载的可执行段内）；未找到则返回明确错误。
   - 宿主提供独立内部 RAM 栈（16 字节对齐，默认 16KB 可配置）；调用前后校验栈指针落在栈区间、返回地址合法（模拟器中强制 PC/返回落点检查），调用返回后释放代码段、数据段、栈并确认无泄漏。
   - 重复加载同一模块两次时，第二次 `.data/.bss` 恢复初始状态，证明无跨次脏状态残留。
4. **模拟器与真机的差异化防护（诚实分级）**
   - **模拟器（强防护）**：指令预算（默认每次入口调用 ≤ 10,000,000 条指令，可配置）耗尽即中止并报 `INSTRUCTION_BUDGET_EXCEEDED`；CPU hook 拒绝向未映射地址读写、拒绝执行非可执行映射段、拒绝越过宿主导出桩；单用例墙钟超时 ≤ 10s。
   - **真机（弱防护，仅对受信模块）**：无 MMU，无法阻止模块越界写坏其他内存、关中断死循环或触发看门狗复位。可做的是显式二次确认、独立大栈、看门狗/耗时上限告警与日志；任何超时重启都不能宣称"安全恢复"。真机 P0 默认不在开机路径自动运行任何 `.elf`。
5. **平台解耦与可读错误**
   - ELF 解析、重定位、映射校验核心尽量写成不依赖 Arduino `String`/`SD_MMC` 的 C++17 核心（输入字节缓冲或只读 reader + 分配/释放回调 + 符号表回调），固件外壳负责 SD 读取，测试 harness 复用同一核心，避免"测试一套 Python loader、固件另一套 C++ loader"。
   - 统一错误结构（错误码枚举 + 简短 UTF-8 消息）；至少区分：格式/机器类型不符、段越界、段尺寸超限、重定位越界、未知重定位类型、未导出符号（带符号名）、存在动态依赖、缺少入口、指令预算耗尽、内存访问违规。串口输出对应中文/英文可读诊断。
6. **真实 Xtensa 模拟器一键验证**
   - 用 `xtensa-esp32s3-elf-g++`（本环境已见 `/opt/xtensa-esp/bin`，GCC 13.2.0）交叉编译测试加载 harness 与多个测试模块 ELF；加载 harness 与固件共用第 5 条的加载核心。
   - 在 x86 宿主机上以 **Unicorn Xtensa 源码编译版** 或 **QEMU Xtensa** 运行 Xtensa 机器码，验证模块代码真实执行（PC 命中模块代码段、入口返回值与内存/宿主 API trace 一致），禁止仅用 Python 按约定返回值假装执行。
   - 环境备注：本沙箱当前 Python `unicorn 2.1.4` 官方 wheel **不含 `UC_ARCH_XTENSA`**，因此测试脚本需自动使用源码构建的 Xtensa Unicorn 库或 QEMU Xtensa，并在缺失时**明确失败并打印构建/安装指引（默认不得静默 skip 计为通过）**。
   - 接入 `tests/run_all.py` 的 `TESTS`：新增"Xtensa ELF 加载模拟"测试组；原有 8 个测试组不退化（目标由基线 8/8 变为全部通过，如 9/9）。现有 `tests/sim_common.py` 的 PIL 200×200 画布继续用于 UI 测试，不替代 CPU 模拟器。

#### P1（Should have — 紧随 P0）

1. **扫描、列表与设置/文件管理入口整合（只展示与确认后运行）**
   - `modulesScan()` 同时识别 `.elf`（注意 `ActModuleInfo` 当前内嵌 `ActModuleHeader`，需增加 `format` 字段或用独立 ELF 列表，不把裸 ELF 伪装成 CRC 已验证的 ACTM；显示名取文件名 stem，默认图标取 `ui.h` 合法 `IconKind` 如 `IC_BOLT`，不改 `IC_COUNT=42` 顺序）。
   - 设置页目前仅显示 `模块%d`（`apps_net.cpp`）：增加模块列表/详情与"运行 ELF"确认项（展示校验结果、大小、错误原因），或在 Launcher/独立测试页提供入口；不自动注册到 Launcher 常驻。
   - 文件管理（`apps_files.cpp` 当前非 MP3 一律 `IA_EDIT` 当文本打开）：对 `.elf` 分支到确认/运行页或专用 runner Activity（`Intent.data` 传完整路径，`finish(IntentResult)` 返回 `ok` 与摘要），避免把 ELF 当文本编辑。
2. **受控宿主绘图回调**：导出 `drawPixel(x,y,color)`、`fillRect(x,y,w,h,color)` 等 C 回调并做屏幕边界/次数限制；若后续模拟 UI 可用模拟内存位图断言绘制结果（仅作附加断言，核心 ELF 验证仍靠 Xtensa CPU 模拟器）。
3. **可选兼容入口与简单元数据**：可选支持 `main(int argc, char** argv)` 包装入口；可选 sidecar `.elf.json`（名称、版本、图标、期望 ABI），不改裸 ELF 也可运行。
4. **长期驻留 Activity（只有解决注销后才可做）**：`AppRegistry` 当前只有 `add`（同名覆盖）**没有 `remove`**，`AppManager::pop()` 只调 `destroy` 不解除注册，`AppDescriptor` 还保存裸 `name/label/app` 指针。因此驻留模块必须先补 `AppRegistry::remove`、确保弹栈/无在栈实例后才卸载，并固定所有名字/回调内存生命周期；未完成前只允许一次性执行并释放。

#### P2（Nice to have — 后续增强）

1. 可选数字签名或 ACTM 包装分发（复用 CRC32 做完整性非安全校验，签名校验防篡改）与版本白名单。
2. 静态 `INIT_ARRAY/FINI_ARRAY` 受控调用（限定次数与预算）及更丰富的纯 C API 能力。
3. 模块开发模板、`readelf` 检查脚本与构建参数 preset（生成编译参数清单和示例 `.elf`）。
4. 轻量性能指标展示（加载耗时、映射字节数、模拟指令数）。

### 3.4 UI Design Draft（P1 界面简稿）

- 模块详情/运行页：顶部统一 `uiPageHeader("原生模块")`；中部列表/卡片显示文件名、大小、校验状态（"ELF 校验通过"/错误原因）、执行模式（"一次性运行"）；底部提示 `BOOT 返回 · 确认运行`。
- 点击运行后弹二次确认（"未签名原生代码仅在受信来源下运行"）；执行结束用结果页或 `IntentResult` 展示 `ok`、退出码与截断后的日志摘要，不阻塞主循环 UI 刷新（一次性短任务同步调用，超时仅模拟器强保证）。

## 4. 非目标（Non-goals）

1. 完整 Linux `dlopen`、动态 glibc/newlib 链接、惰性 PLT 绑定或通用 POSIX 进程模型。
2. `DT_NEEDED` 共享库依赖树解析、多模块间相互符号依赖（P0 只解析固件显式导出表）。
3. 宣称在无 MMU 的真机上安全隔离任意未经验证的第三方二进制；扫描即自动执行、开机自启外部 ELF 均明确排除。
4. 多线程原生模块抢占调度、跨模块后台守护任务（P0/P1 均不做）。
5. 在模拟器验证通过后宣称真机已验证（沙箱无 ESP32-S3 真机，真机测试明确标注未覆盖）。

## 5. 验收标准与成功指标

### 5.1 可量化、可复现验收标准

1. **回归兼容**：`python3 tests/run_all.py` 退出码为 0；原 8 个测试组全过，新 ELF 测试组加入 `TESTS` 后总计全过（当前基线 8/8，新增 1 组后为 9/9）。`moduleVerify` 对原 `.bin` 的 magic/ABI/尺寸/CRC 校验用例不变。
2. **正向机器码执行（≥ 3 个真实交叉编译 ELF）**：
   - 基础模块：`act_module_entry` 返回预定非平凡常量（如 `0x12345678` 对应的 32 位结果或 `42`），模拟器记录到 PC 实际进入模块 `PT_LOAD` 可执行段并执行指令（非仅调用宿主桩）。
   - 全局变量模块：验证 `.data` 初值正确、`.bss` 初始为 0、连续写入/读取正确；同一加载器第二次加载新实例时变量恢复初始值。
   - 宿主 API 模块：调用导出表中的宿主函数和 `log_write`，断言返回值包含宿主函数结果、日志 trace 精确匹配，未定义符号无法被意外解析到表外地址。
3. **畸形 ELF 拒绝矩阵（≥ 12 个独立负例）**：至少覆盖坏 magic、ELF64、大端序、非 `EM_XTENSA`、不支持的 `e_type`、phdr 截断、`p_offset+p_filesz` 越界/整数溢出、`p_filesz > p_memsz`、段重叠或超出加载 arena、映射总尺寸超限、重定位目标越界、未知重定位类型、未导出符号（断言错误文本含符号名）、含 `PT_INTERP`/`DT_NEEDED`、缺少 `act_module_entry`。
   - 每个负例：返回失败与明确非零错误码 + 可读消息；内存 canary 字节前后不变；已分配内存全部释放（测试分配器泄漏计数为 0）。
4. **跑飞与越界模拟（2 个专用模块）**：死循环模块在指令预算耗尽时被中止并返回 `INSTRUCTION_BUDGET_EXCEEDED`（测试墙钟 ≤ 10s）；写未映射地址模块被内存 hook 拦截并返回内存访问错误。随后在全新模拟器实例中运行正向模块仍成功。
5. **证据与诚实标注**：测试日志输出交叉工具链版本、模拟器类型/版本、被测 ELF 的 sha256 与 `e_machine/e_type` 摘要；文档或测试报告明确写明"真机硬件运行未覆盖（沙箱无真机）"。

### 5.2 成功指标

- 上述正/负/跑飞用例通过率 100%，默认测试流程无静默 skip。
- 正向用例中模块函数返回结果与预期一致率 100%，宿主 API trace 匹配率 100%。
- 负例在跳转入模块代码前拒绝率 100%（跑飞与运行期越界用例除外，二者须在预算/内存 hook 触发时中止且不影响后续独立用例）。

## 6. 风险与诚实边界

| 风险 | 影响 | 对策 / 诚实说明 |
| --- | --- | --- |
| ESP32-S3 无 MMU | 真机上模块越界写、关中断死循环可直接崩溃或触发复位，无法承诺进程级沙箱 | 只运行受信模块、显式二次确认、一次性短任务；强内存/指令预算仅宣称模拟器内有效 |
| PSRAM 不可执行 | 把 `.text` 分配到 PSRAM 会取指异常或 HardFault | `.text` 强制放内部可执行 RAM；链接映射与分配失败时返回明确错误，绝不退而执行 PSRAM |
| Xtensa windowed ABI（`CALL8/ENTRY/RETW`）与栈/PS 寄存器 | ABI 或栈对齐不匹配会导致返回窗口错误、栈破坏；部分模拟器对 windowed 寄存器/溢出模拟不完整 | 加载器 harness 与被测模块统一工具链与 ABI 编译；16 字节栈对齐；选型时实测确认 Unicorn Xtensa 分支或 QEMU Xtensa 对 windowed 模式的支持 |
| GOT / literal pool / 重定位类型与链接脚本差异 | 编译参数不同会产生额外重定位或跨段调用范围问题 | 固定模块编译 preset；先对样例 ELF 跑 `readelf -r -d -l` 固化支持集合；不支持的一律拒绝而非猜测 |
| C++ `String` / `Canvas` / `std::function` 跨模块 ABI | 不同编译选项或内存布局造成堆破坏 | 只导出版本化纯 C 函数表和 POD 缓冲区；绘图通过窄 C 回调封装 |
| 官方 Python Unicorn 无 Xtensa | 直接 `import unicorn` 无法建立 Xtensa 模拟器 | 测试脚本定位/构建 Xtensa Unicorn 或 QEMU Xtensa；未就绪时明确失败并给出可复现构建命令，不静默跳过 |
| 栈大小与堆碎片 | 多次加载或复杂模块耗尽可能执行内存 | 限制单次映射与栈尺寸、运行后完整释放、测试分配器统计峰值与泄漏 |
| 真机缓存一致性 | 写入 IRAM 后未同步缓存可能执行旧指令 | 架构师核实 ESP32-S3 对应 cache writeback/invalidate API 并纳入加载收尾 |

## 7. 默认假设与待确认项（非阻塞，给默认结论）

以下均给出默认决策，**不需要用户额外回答即可开工**；仅架构师在实现验证中按实测微调技术细节：

1. **e_type 默认策略**：优先支持 `ET_DYN`；`ET_EXEC` 只在 `p_vaddr` 落在加载器专用 arena 内时支持，否则拒绝。若 Xtensa 工具链生成可用 `ET_DYN` 困难，架构师可退回"链接到固定专用 arena 地址的 `ET_EXEC`"作为 P0 默认，并用 `readelf` 证据锁定链接脚本。
2. **入口符号默认**：固定 `act_module_entry`，`main` 放 P1；不使用任意猜测符号名。
3. **卸载默认**：P0 一律一次性执行后释放（已论证可安全卸载的前提是未注册进 `AppRegistry`）；驻留 Activity 放 P1 且必须先补 `AppRegistry::remove` 与栈内引用清理。
4. **UI 优先级默认**：P0 用命令行/测试入口与专用 API 跑通核心；`.elf` 扫描展示、设置页详情和文件管理点击运行放 P1（P0 若顺带改扫描，也不得改变 `.bin` 行为或自动执行）。
5. **模拟器选型默认**：优先评估源码编译的 Xtensa Unicorn（易做单指令计数、PC 与内存 hook），若 windowed ABI 实测不通过则切 QEMU Xtensa（用 `-d` 日志、半主机或自定义测试设备通信采集结果）；两者都运行真实 Xtensa 机器码。
6. **重定位默认清单**：不预先写死超出实测的类型表；架构师以固定编译参数生成最小样例并用 `readelf -r` 确认最小必需集（至少处理绝对 32 位地址类重定位），其余类型一律显式报错。
7. **Open Questions（仅实现期架构确认，不阻塞产品范围）**：windowed ABI 下 `entry` 的精确函数指针签名、ESP32-S3 可执行堆分配与缓存同步 API、所选模拟器对窗口寄存器异常的处理细节。以上由架构师通过最小样例实测关闭。
