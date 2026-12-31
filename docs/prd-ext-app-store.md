# 外置 ELF 应用管理、应用市场与远程认证规则 — 增量 PRD

- 作者：许清楚（Xu）
- 项目：`fzsz-mrjiang32/activitized-esp32`（本地 `/workspace/activitized-esp32`）
- 档位：简单增量 PRD（只定义本轮增量需求、契约与验收，不包含业务代码实现）
- Language：简体中文；固件语言 C++17（Arduino / PlatformIO，env `esp32s3`）；工具与测试编排 Python 3；纯逻辑单测使用宿主机 `g++` 与 `qemu-xtensa`
- Project Name：`ext_app_store_auth`
- 原始需求复述：
  1. “如果同时选了密码和私钥 那到底是密码登录还是私钥登录？类似这样的问题 一定要调查清楚”
  2. “另外，请确认在编写的过程中调用了标准的 activity API 和 intent。 并确保外置的应用 有一个应用管理器可以管理（在这里放个应用市场，通过 GitHub / gitproxy 下载 /store 的应用。 标准化 ELF 格式。ELF 内嵌 应用图标和元数据 更新 README 去 AI 味”
  3. “添加单元测试 集成测试 编译断言 严防不合规现象，并将不合规现象的典型写入仓库”
- 前序依赖（不在本文重复其基础设计）：`docs/prd-elf-loader.md`、`docs/design-elf-loader.md`、`src/elf_loader.*`、`src/module_elf.*`、`src/elf_runner.cpp`、`include/act_module_api.h`。ELF32 加载、重定位白名单、一次性运行和卸载释放沿用上一轮契约。

## 1. 调查结论专节（密码/私钥、ADB 配对码）

### 1.1 SSH 密码与私钥并存：现状事实、根因与风险

代码证据均在 `src/apps_remote.cpp`、`src/ssh_client.cpp`：

| 场景 | 当前代码路径（事实） | 实际行为 | 风险 |
|---|---|---|---|
| 密码和私钥都填了/选了 | `RemoteState` 同时持久化 `pass` 与 `keyPath`（NVS namespace `"remote"` 的 `"pass"`/`"key"`，见 `apps_remote.cpp:100,163,176`）；`PH_CONNECTING`（约 582-588 行）写 `if (s->keyPath.length() && s->key.key.type != SshKey::NONE) connectWithKey(...) else connect(...pass...)` | 只要 `keyPath` 非空且内存里 `key.type != NONE`，就一定用私钥；密码被忽略。UI 同时展示密码行和密钥文件名，不告诉用户哪个生效 | 用户以为在用密码登录，实际用的是私钥身份；排查服务器授权/账号权限时误判登录身份 |
| 私钥公钥被服务器拒绝 | `ssh_client.cpp:732` 公钥被拒直接返回失败，`PH_CONNECTING` 失败后进 `s->err` | 不回退密码（这一点本身是安全的） | 行为本身正确，但用户不知道是“私钥被拒”还是“密码错了”，且无法区分当前是哪种方式失败 |
| 私钥路径已选，但文件损坏、被删或加密不支持 | `s->key.key.type == SshKey::NONE`；`rmOnResult`（787-799 行）里 `sshKeyLoadFile` 失败时不设 `s->err`（仅当 `sshKeyLoadFile` 成功但 `sshKeyPublic` 失败才设 `"私钥格式/加密不支持"`）；`create`（约 895 行）加载失败也不报错 | 运行时落入 `else` 分支，**静默改用密码登录**；同时 `rmSyncLabels`（308-310 行）只看 `s->keyPath.length()`，密钥行仍显示私钥文件名 | 用户看着“密钥: id_xxx”的标签，以为走了密钥认证，实际密码已发往服务器；私钥文件丢失也不报警 |
| 选了私钥后又打开文件选择并点取消 | `rmOnResult`：`s->keyPath = r.ok ? r.data : "";`（790 行） | 取消（`r.ok == false`）把已保存的 `keyPath` 清空，下次连接变成密码登录 | 一次误触取消就改掉认证方式，无任何提示 |
| 想显式清除私钥回到密码登录 | 没有独立的“清除私钥/切换认证方式”控件，只能寄托于取消选择或手动清字段 | 无稳定、可见的入口 | 用户无法可靠地从密钥态切回密码态 |

根因归纳（三点）：
1. 把“`keyPath` 非空”和“`key` 已加载成功”拼成隐式分支条件，没有独立的“用户选择的认证方式”状态；`keyPath` 存在但加载失败时分支条件塌陷到密码。
2. 显示层（`rmSyncLabels`）与运行层（`PH_CONNECTING`）读取的状态不一致：一个只看路径字符串，一个看路径加 `key.type`。
3. 结果回调把“选择结果为空/取消”和“显式清除”混成同一赋值表达式；README 里写的「不使用密钥（密码登录）」入口与代码实际行为对不上（代码里取消选择就是靠清空 `keyPath` 达到类似效果，且连带把取消选择也变成清除）。

### 1.2 ADB 配对码歧义：现状事实、根因与风险

- 键盘标题写的是 `配对码(可空)`（`adbPairEdit`，`apps_remote.cpp:398`），暗示留空有特殊含义，但 UI 没有说明“留空 = 不配对，直接连 5555”。
- 键盘回调（约 564 行）：`else if (f == 2) { s->adbPairCode = v; if (s->adbPairCode.length() < 6) s->adbPairCode = ""; }`。用户输入 1~5 位（或含非数字字符后 trim 不足 6 位）时，值被**静默清空**。
- `adbPairSubmit`（342-363 行）：仅当 `s->adbPairCode.length() == 6` 才调用 `adbPairWifi`；否则直接落入后面的 `adbAddDev` + `PH_CONNECTING`（走 5555 直连 `connectAdb`）。
- 附带问题：长度等于 6 时只查 `length()`，不查是否全为 ASCII 数字（例如 `"12a456"` 也会送进 `adbPairWifi`）。

后果：用户手滑少输一位配对码，系统不是提示“配对码不完整”，而是悄悄当成“无需配对，直连已配对设备”。若设备其实还没配对，最终只报一个底层 TCP/连接失败，用户很难想到是配对码被吞了。

### 1.3 本轮新规则（P0，必须实现且被纯函数单测覆盖）

把认证决策和配对码决策抽成**不依赖 Arduino 的纯函数**（建议放 `src/auth_policy.h` / `src/auth_policy.cpp`，只含 `<stdint.h>` / `<stddef.h>` 与定长输出，不用 `String`）。UI（`apps_remote.cpp`）只收集输入、调用纯函数、按决策结果执行或报错；单测直接链接这份生产 `.cpp` 测试，禁止在 Python 里重写一份规则自测。

#### SSH 认证规则 R-SSH

1. 显式认证方式字段：新增 `authMethod`，取值 `SSH_AUTH_PASS = 0`（密码）、`SSH_AUTH_KEY = 1`（私钥），持久化到 NVS `"remote"` 的 `"authMethod"`（`uint8_t`/`uint32_t`）。密码 `pass` 与 `keyPath` 仍可并存于配置中，但**用哪个由 `authMethod` 唯一决定**，不再由 `keyPath.length()` 隐式决定。
2. 旧配置迁移：开机读 NVS 时若没有 `authMethod` 键，按 `keyPath` 非空迁移为 `KEY`、为空迁移为 `PASS` 并写回。迁移为 `KEY` 后立即尝试加载私钥；加载失败进入“密钥不可用”报错状态，**不得**自动把 `authMethod` 改回 `PASS`。
3. 决策矩阵（纯函数输出 `AuthDecision { action, errCode }`，`action ∈ {USE_PASSWORD, USE_KEY, REJECT}`）：
   - `authMethod == PASS`：`pass` 非空 → `USE_PASSWORD`；`pass` 为空 → `REJECT("密码为空")`（除非产品另行明确允许空密码 SSH，本轮默拒绝空密码并在 UI 提示，不静默拿空串试）。
   - `authMethod == KEY` 且 `keyPath` 非空、私钥已成功加载（`key.type != NONE` 且公钥/签名材料就绪）→ `USE_KEY`，即使 `pass` 也非空。
   - `authMethod == KEY` 但 `keyPath` 为空、私钥文件读取失败、格式损坏、加密不支持（`key.type == NONE`）→ `REJECT("私钥未加载或格式不支持")`。**任何路径都不得落入 `USE_PASSWORD` 或调用 `ssh.connect(...)`。**
   - 私钥登录时服务器拒绝公钥（`connectWithKey` 返回 false）→ 连接结束进 `PH_ERR`，错误信息明确写“私钥认证被服务器拒绝”（或原始 ssh error 加前缀“私钥认证失败：”），**绝不回退调用密码 `connect`**。
4. 取消文件选择保留现场：`rmOnResult` 收到 `IR_PICK_KEY` 时，若 `!r.ok` 或 `r.data.length() == 0`，直接 `return`（或只刷新 label，不改 `keyPath`/`authMethod`/`key`/`pass`）。旧代码 `s->keyPath = r.ok ? r.data : "";` 必须删除，并列入反模式库。
5. 选中新私钥的处理：`r.ok && r.data.length()` 时，先加载到临时 `SshKey` 对象，成功后再替换 `s->key` 与 `s->keyPath`，并把 `authMethod` 设为 `SSH_AUTH_KEY`、持久化；若新文件加载失败（含加密不支持），不破坏原可用私钥（或明确清空新选择并置错误态——默认策略：**保留原私钥与原 `authMethod` 不变，弹出/显示“所选私钥加载失败，已保留原设置”**），全程不出现“静默用密码连上”的分支。
6. 显式切换与清除入口（不破坏现有 5 行布局公式）：
   - 保留 5 个配置字段与 `connectBtn` 的现有布局，保留字面量 `"uiTabs(c, modes, 3, (int)mode)"` 与 `"s->panel.add(s->connectBtn)"`，且满足 `test_static.py::test_layout_regressions` 的 `cfg_y0 + 4*(cfg_h+cfg_gap) + cfg_h < btn_y`。不要新增第 6 个固定输入框去挤 `CFG_BTN_Y`。
   - 推荐做法：把第 5 行（原“密钥”行，index 4）改为“认证”行，点击后弹出现有统一组件 `uiActionList`，动作列表 3 项：「使用密码登录」「选择 SD 私钥」「清除已选私钥」（也可在列表顶部显示当前生效方式）。底部连接按钮保持原位。
   - 「使用密码登录」：`authMethod = PASS` 并保存；已加载私钥可保留在内存/NVS 以便切回，UI 必须清楚显示当前生效的是密码。
   - 「清除已选私钥」（需二次确认或 `uiActionList` 内明确二次确认项）：清 `keyPath`、`s->key.clear()`、NVS `"key"` 置空字符串，并把 `authMethod` 置为 `PASS`（这是用户显式动作导致的切换，允许发生），保存后刷新 label。
7. UI 标明当前生效方式：`rmSyncLabels` 第 3 行（密码行）与第 5 行（认证/密钥行）不得互相误导，统一由 `authMethod` 和私钥加载状态生成 label：
   - `PASS`：认证行显示 `"认证: 密码（点此更改）"`，密码行照常显示 `********` 或 `未设置`。
   - `KEY` 且私钥加载成功：认证行显示 `"认证: 私钥 <文件名>"`。
   - `KEY` 但私钥加载失败：认证行显示 `"私钥错误! 点此处理"`（不得只显示文件名假装正常），点「连接」在 `rmStart` 阶段直接给出明确错误，不进入 `PH_CONNECTING` 的网络分支。

#### ADB 配对码规则 R-ADB

1. 语义二分：trim 后长度为 0 = 用户明确选择“不配对，直连 5555”；trim 后非空 = 用户要求配对，必须是**恰好 6 个 ASCII 数字**（`'0'..'9'`），不接受空格内嵌、字母或其他字符。
2. 键盘编辑回调不再做 `if (length < 6) s->adbPairCode = ""` 静默清空，原样保存用户输入；键盘标题改为 `"配对码(留空直连)"`，编辑页 label 显示规则提示 `"6位数字配对；留空直连5555"`。
3. `adbPairSubmit` 先调纯函数 `adbPairDecision(trim(code))`：
   - 返回 `ADB_PAIR_DIRECT`（空串）→ 走原直连流程（`adbAddDev` + `PH_CONNECTING`，`adbPort` 非 5555 时提示或按当前端口连接，默认 5555）。
   - 返回 `ADB_PAIR_RUN`（6 位数字）→ 调 `adbPairWifi`；失败进 `PH_ERR` 显示配对错误并保留输入便于修改，不直连；成功后清空 `adbPairCode`、`adbPort = 5555`、给出“配对成功，连接 5555”提示，再走直连 shell。
   - 返回 `ADB_PAIR_INVALID` → 设置 `s->err = "配对码须为 6 位数字，或留空直连"`、`s->phase = PH_ERR`（或原地错误提示），**断言/测试保证 `adbPairWifi` 与 `connectAdb` 调用次数均为 0**。
4. 同类排查扩展（工程师自查清单，P0 一并核对本轮触碰代码）：凡涉及“可空参数 + 格式校验”的输入框，一律禁止“格式不合法就赋空值再走默认分支”的写法；所有校验失败必须显式反馈。

## 2. Product Goals 与 User Stories

### Product Goals（3 个正交目标）

1. 认证行为可预期：SSH/ADB 的登录与配对方式由用户显式选择或明确的空值语义决定，取消、损坏、缺字段一律显式反馈，消除一切静默降级和状态与显示不一致。
2. 外置应用可管理、可识别：ELF 内嵌标准元数据与图标，新增宿主 Activity `appmgr` 统一管理外置应用的查看、导入、更新、卸载和经二次确认的启动；不把外置 ELF 伪装成原生 `App*`。
3. 应用市场可信分发且全程可验证：仓库 `/store` 提供机器生成并自检的应用索引；设备端经 GitHub 直连或可配置 gitproxy 下载，强制 HTTPS、大小、SHA-256、ELF 预检和内嵌元数据一致性校验，临时文件原子提交；纯 C++ 单测、QEMU 集成测试与双向反模式测试纳入默认测试套件。

### User Stories

1. As a 同时使用密码和私钥的 SSH 用户，I want 在远程页清楚看到当前生效的认证方式并能显式切换，so that 连接时不会在我不知情的情况下换用另一种凭据。
2. As a 选私钥登录的用户，I want 在取消文件选择或私钥文件损坏时保留原设置并得到明确报错，so that 不会误把密码发给服务器或连错身份。
3. As a 用 ADB 配对的用户，I want 配对码输错位数时立即收到格式错误提示，so that 不会把“输漏一位”误判成设备未配对或网络故障。
4. As a 模块开发者，I want 用一条标准 `objcopy` 命令把 `meta.json` 和 200 字节图标注入编译好的 Xtensa ELF，并用脚本生成商店索引，so that 不必改链接脚本也不用担心 `--gc-sections` 把元数据删掉。
5. As a 设备用户，I want 在「应用」里浏览外置应用的名称、图标、版本和说明，二次确认后运行、从 SD 导入或卸载，so that 不用在文件管理器里靠文件名猜每个 ELF 是干什么的。
6. As a 网络环境访问 GitHub 不稳定的用户，I want 在应用市场里选择 GitHub 直连或 gitproxy 前缀（也可自定义前缀），so that 能拉到商店列表并安装通过大小和 SHA-256 校验的包；失败时不会留下半个文件。
7. As a 维护者，I want 仓库保存真实历史反模式和机器可执行的双向测试，so that 以后有人改回“静默回退密码”或“绕过 Intent 传全局变量”时测试必然变红。

## 3. ELF 标准化与内嵌元数据/图标（P0）

### 3.1 与加载器运行契约的关系

本轮不改变上一轮已实现的加载契约（见 `src/elf_format.h`、`src/elf_loader.*`、`include/act_module_api.h`）：

- 文件仍为裸 Xtensa ELF32：`ET_DYN`、`ELFDATA2LSB`、`EM_XTENSA(94)`，入口符号 `act_module_entry`，C ABI 签名为 `int32_t (const ActModuleApi*, const char* arg, uint32_t arg_len)`（注意 `module_elf.h`/`elf_runner.cpp` 调用侧 `arg_len` 用 `uint32_t`，与 `ACT_MODULE_ENTRY`  typedef 一致）。
- 重定位仅 `R_XTENSA_NONE(0)`、`R_XTENSA_GLOB_DAT(3)`、`R_XTENSA_RELATIVE(5, r_addend=0)`；禁止未定义外部 PLT 函数、`PT_INTERP`、`DT_NEEDED`；宿主能力只经 `ActModuleApi` 表传入，`ACT_MODULE_API_VERSION` 当前为 `1u`。
- 元数据与图标存放在**非加载节**中：只通过 ELF section header 表（`SHT_PROGBITS = 1`）定位，节 `sh_flags` 不得含 `SHF_ALLOC(0x2)`，地址 `sh_addr` 应为 0，且文件区间 `[sh_offset, sh_offset+sh_size)` 不要求也不允许被 `PT_LOAD` 映射。**加载器照常只映射 `PT_LOAD` 段，元数据节不进入可执行内存，运行期 `elfUnload` 生命周期不受其影响。**
- `elf_loader.cpp` 现有的节表边界预检（`shnum != 0` 时要求 `shentsize == 40` 且 `shoff + shnum*40 <= fileSize`，失败报 `ELF_ERR_SECTION_BOUNDS`）继续生效，保证畸形节表在运行前就会被拒绝。

### 3.2 节规范与读取方式

| 节名 | 类型/标志 | 内容 | 大小约束 |
|---|---|---|---|
| `.act.meta` | `SHT_PROGBITS(1)`，`sh_flags` 不含 `SHF_ALLOC` | UTF-8 编码 JSON 文本，**不带结尾 NUL**，不含 UTF-8 BOM | `sh_size` 在 `[2, 2048]` 字节内（宏 `ACT_META_MAX_BYTES = 2048`） |
| `.act.icon` | `SHT_PROGBITS(1)`，`sh_flags` 不含 `SHF_ALLOC` | 40×40 1-bit 点阵，MSB 在左，每行 5 字节，共 200 字节；bit=1 为前景像素（与 `kIconData` / `drawBitmap` 的位序一致） | `sh_size == 200`（与 `ICON_BYTES` 完全相等，常量关系加 `static_assert`） |

读取与绘制要求：

- 解析入口的纯核心签名形如 `bool actMetaParse(const uint8_t* file, size_t fileSize, ActPkgMeta& outMeta, uint8_t iconOut[200], uint32_t& flagsOut, ActMetaErr& err)`（具体签名架构师可微调，但必须按显式长度切片处理，禁止把 ELF 映射内存当 C 字符串 `strlen`/`strstr`）。
- 节头遍历：用小端 `rd16/rd32` 读取（参考 `elf_loader.cpp`，不直接对未对齐地址强转指针）；校验 `shnum > 0`、`shentsize == 40`、`shnum` 上限（建议 `<= 512` 防异常大表空转）、`shstrndx < shnum`、`.shstrtab` 在文件内且以 NUL 结尾、每个 `sh_name` 落在 `.shstrtab` 的 NUL 终止字符串内。
- 同名节去重：`.act.meta` 或 `.act.icon` 若出现 **2 次及以上**，一律报 `META_ERR_DUP_SECTION` 拒绝，避免不同工具读到不同副本。
- 固件外壳省 RAM 做法（推荐）：先用 `lseek`/`read`（POSIX 路径 `/sdcard/...`）只读 `Ehdr`（52B）、节头表、`shstrtab` 片段和两个目标节，不必为读元数据把整个 ELF 读进 RAM；`ActPkgMeta` 用定长 `char` 数组输出（`id[33]`、`name[65]`、`version[33]`、`author[65]`、`description[257]`），不依赖堆上 `std::string` 增长。
- 图标绘制：`.act.icon` 的 5 字节行跨度正好等于 Adafruit_GFX `drawBitmap` 对 40px 宽点阵的行跨度，可直接 `c.drawBitmap(x, y, iconBits, 40, 40, 1)`（调用前先清背景色），无需逐像素转换；无有效内嵌图标时使用内置 `uiIcon(c, IC_BOLT, ...)` 或 `IC_FOLDER` 兜底，不临时联网下载图标。

### 3.3 `.act.meta` JSON 字段契约

字段名固定小写下划线风格。解析器为纯 C++ 严格 JSON 子集解析器（新增，不复用 `online.cpp` 的 `static jsonGet` 或 `apps_social.cpp` 的 `ghStrAfter` 字符串查找，也不引入 ArduinoJson 依赖）：

- 通用语法要求：UTF-8 合法（拒绝孤立代理项、overlong 编码、裸 `0xFF` 等）；字符串内不得出现未转义的 `< 0x20` 控制字符；支持标准转义 `\" \\ \/ \b \f \n \r \t` 与 `\uXXXX`（含合法代理对转 UTF-8）；顶层必须是 JSON object，顶层结束后只允许空白字符（拒绝 `{} {}`、尾部多余字节）；拒绝重复同名键（防止固件解析器与 Python `json.loads` 对重复键取值不一致）；整数拒绝前导零（`01`）、浮点数与指数形式充当整数版本号。未知字段忽略（向后兼容），但未知字段值本身必须是合法 JSON。

| 字段 | 类型 | 必填 | 约束 |
|---|---|---|---|
| `format_version` | integer | 是 | 必须 `== 1`（常量 `ACT_META_FORMAT_VERSION = 1`） |
| `id` | string | 是 | 包名，严格匹配 `^[a-z0-9_]{2,32}$`；天然禁止 `/`、`\`、`.`（含 `..`）与路径穿越；同时作为安装后的规范文件名 `<id>.elf` 的基名 |
| `name` | string | 是 | 显示名，UTF-8 非空，字节长度 `1..64`（不含 NUL），不得含 `\n`/控制字符；UI 超出宽度用 `txtEllipsize` 截断 |
| `version` | string | 是 | 版本串，字节长度 `1..32`，只允许 `[A-Za-z0-9.+-]`（建议语义化版本如 `1.0.0`，但不强制三段数字） |
| `author` | string | 否（缺省空串） | UTF-8，字节长度 `0..64`，无控制字符 |
| `description` | string | 否（缺省空串） | UTF-8，字节长度 `0..256`，允许 `\n` 但 UI 单行显示时替换为空格并截断；其他控制字符禁止 |
| `entry` | string | 否（缺省 `"act_module_entry"`） | 若填写，必须等于 `"act_module_entry"`；不等于则判元数据非法（与加载器固定入口契约一致） |
| `abi` | integer | 是 | 必须 `== ACT_MODULE_API_VERSION`（当前 `1`）；不匹配视为 ABI 不兼容，商店安装与更新一律拒绝 |
| `icon` | string | 否（缺省 `"inline:.act.icon"`） | 若填写，必须是 `"inline:.act.icon"`；其他值判非法（P0 不支持外链图标路径或 base64） |

### 3.4 分级兼容与非法元数据处理策略

这里把“裸 ELF 能跑”和“正式上架/入库必须规范”拆开，避免误伤已有裸 ELF，又保证商店和安装库干净：

| 文件状态 | 文件管理 / `elfrun` 裸入口 | 应用管理器列表展示 | 应用管理器「导入安装」 | 商店上架与商店下载安装 |
|---|---|---|---|---|
| 无 `.act.meta` 且无 `.act.icon`（裸 ELF） | 允许（通过原有 ELF 预检 + 二次确认即可运行） | 显示为“未封装 ELF”兼容条目：名称取文件基名、图标用内置兜底、标注“无元数据”；可运行（仍走 `elfrun` 确认）或卸载/删除 | **拒绝**，提示“缺少内嵌元数据/图标，请按标准格式打包”（不让未封装文件混入受管安装库） | 拒绝上架/拒绝安装 |
| 只有 `.act.meta` 无 `.act.icon`，或只有 `.act.icon` 无 `.act.meta` | 允许按裸 ELF 预检运行 | 元数据字段能合法解析则显示并标注“元数据不全”；否则按裸 ELF 兜底并标注“元数据损坏” | 拒绝 | 拒绝 |
| `.act.meta` 存在但非法（超长、截断、非 UTF-8/JSON、坏 `id`、`abi` 不符、未知 `entry` 等）或 `.act.icon` 长度非 200B、或同名节重复 | 不阻塞 ELF 机器码预检本身：允许按裸 ELF 走 `elfrun` 二次确认运行，但界面必须提示“内嵌元数据无效，按未封装 ELF 处理”；**禁止展示截断或解析失败的脏字符串**，名称回退文件名、图标回退内置图标 | 标注“元数据无效”，允许删除；若文件位于规范 `<id>.elf` 路径且被篡改，提供删除与重新从商店安装引导 | 拒绝 | 拒绝安装；已安装包本地复检发现元数据损坏时在详情页标红并禁止一键更新为坏包 |
| 元数据齐全合法、`abi` 匹配，ELF 预检未过（`elfModuleInspectFile` false） | 禁止运行（沿用 `elfrun` 现有 `!verified` 禁止逻辑） | 显示“ELF 预检未通过”及原因 | 拒绝 | 拒绝安装 |

说明：商店和“导入安装”采取严格拒绝策略，是为了不让坏元数据包污染管理器；裸 ELF 运行层降级不展示任何不可信元数据字段，只回退到文件基名与固定文案。

### 3.5 标准打包方式（推荐 objcopy 事后注入）

**推荐标准路径：strip 之后用 `objcopy --add-section` 注入。** 理由：不依赖编译器 `used` 属性与链接器 `--gc-sections` 的保留行为，不需要自定义链接脚本，不改动符号表和重定位，元数据节天然是非 `SHF_ALLOC` 普通节。

标准命令序列（写入 `examples/elf_module/build.sh` 与 README）：

```bash
# 1. 交叉编译（沿用 examples/elf_module/build.sh 的参数）
xtensa-esp32s3-elf-g++ -nostdlib -nostartfiles -fPIC -fno-builtin -fno-stack-protector \
  -fno-tree-loop-distribute-patterns -O2 -fdata-sections -ffunction-sections \
  -I"$ROOT/include" \
  -shared -Wl,--gc-sections -Wl,-e,act_module_entry -Wl,--export-dynamic \
  module.c -o build/module.raw.elf -lgcc

# 2. 先 strip（去掉调试节，减小体积）
xtensa-esp32s3-elf-strip --strip-debug --remove-section=.comment build/module.raw.elf

# 3. 用 objcopy 注入元数据与图标（meta.json 为 UTF-8 无 BOM 无 NUL 文件；icon.bin 恰 200B）
xtensa-esp32s3-elf-objcopy \
  --add-section .act.meta=meta.json \
  --add-section .act.icon=icon.bin \
  build/module.raw.elf build/hello_pkg.elf

# 4. 验证节属性：readelf 或 Python 校验器检查
xtensa-esp32s3-elf-readelf -S build/hello_pkg.elf
```

验收点（写进集成测试）：
- `readelf -S` 输出中 `.act.meta`、`.act.icon` 的 `Type` 为 `PROGBITS`，`Flg` 列**没有 `A`**（无 `SHF_ALLOC`），大小分别等于 `meta.json` 字节数和 `200`。
- 注入后 ELF 仍通过 `elfModuleInspectFile` 预检，并在 `qemu-xtensa` 中正常执行 `act_module_entry` 返回预期值。
- 对注入后的 ELF 再跑 `strip --strip-debug` 验证这两个非调试自定义节仍存在（README 推荐顺序仍是先 strip 后注入）。

备选方式（仅作说明，不作标准构建路径）：源码里写 `__attribute__((section(".act.meta"), used)) static const char kMeta[] = "...";` 与 `__attribute__((section(".act.icon"), used))` 的 200B 数组并配 `static_assert(sizeof(kIcon) == 200)`。注意两点：项目示例编译参数带 `-fdata-sections -Wl,--gc-sections`，未被符号引用的自定义节会被 GC 回收，仅写 `used` 不够，必须改链接脚本加 `KEEP(*(.act.meta))` `KEEP(*(.act.icon))`；且这样编出来的节可能被链进 `PT_LOAD` 带上 `A` 标志，占用加载镜像体积。因此本轮统一以 `objcopy` 注入为准。

`tools/build_store.py` 的注入子功能封装上述 `objcopy` 调用（工具链查找顺序与 `examples/elf_module/build.sh` 一致：优先 `XTENSA_OBJCOPY` 环境变量，其次 `XTENSA_TOOLCHAIN_DIR`，再退到 `PATH` 中的 `xtensa-esp32s3-elf-objcopy` / `xtensa-esp32-elf-objcopy`），并在注入前后校验输入文件没有同名节（已有同名节时先报错或用 `objcopy --remove-section` 显式清理后再注入，不能默默叠出两个 `.act.meta`）。

## 4. 外置应用管理器需求（P0）

### 4.1 Launcher 容量与入口核实结论

已读取 `src/apps_launcher.cpp`、`src/registry.cpp`、`src/registry.h` 核实：

- Launcher 是动态分页的 3×3 网格（`COLS=3, ROWS=3, PER_PAGE=9`），页数由 `pageCount() = (launcherCount() + 8) / 9` 实时计算，没有写死“最多 N 页”；翻页用 `s_page % pageCount()` 环绕；底部页码指示点坐标 `dx = midX + i*14 - (pc-1)*7` 在 `y=194`，3~4 页时横向居中范围很小，不会越界。
- 当前 `registry.cpp` 注册总数为 26（`launcher` 本身 `launcher=false`；`launcher=true` 的内置应用为 slot 0..19 共 20 个，README 中“19 个应用”已过时；非 Launcher 的 `touchcal`/`spotify`/`aicfg`/`asrcfg`/`elfrun` 共 5 个）。`AppRegistry::kMax = 32`，还剩 6 个注册槽。
- **选择：`appmgr` 进入 Launcher。** 注册项：`{"appmgr", "应用", &appMgrApp, IC_FOLDER, 20, true, false}`（`slot=20` 排在现有 20 个内置应用之后，原顺序完全不变；图标复用现有 `IC_FOLDER`，不改 `IconKind` 枚举，`IC_COUNT` 仍为 42）。加入后 `launcher=true` 共 21 个，仍是 **3 页**（9 / 9 / 3），页码点与网格均正常；注册表总数 27 < `kMax(32)`。
- 同时调整设置页入口：`apps_net.cpp` 现有 `case 14`（约 590 行）目前 `mgr.startActivity(Intent(IA_OPEN, "elfrun"))`，改为启动 `Intent(IA_OPEN, "appmgr")`（设置项文案相应改为「应用管理」；`appmgr` 内保留“未封装/全部模块运行”入口通向 `elfrun` 列表，原功能不丢）。
- `apps.h` 增加 `extern const App appMgrApp;`，`registry.cpp` 必须有 `&appMgrApp`（满足 `test_registry_and_launcher_decoupled`）；`appMgrApp` 的 `external` 标志为 `false`（它是内置宿主管理器，不是外部模块本身）。

### 4.2 与 `AppRegistry`、无 MMU 运行模型的关系（诚实边界）

- 当前外置 ELF 是**一次性原生函数调用模块**（`elfModuleRunFile` → 映射内部 RAM → 调 `act_module_entry` → `elfUnload`），不是长期驻留进程，也没有独立 `Canvas` 事件循环。
- ESP32-S3 无 MMU，模块代码直接在同地址空间运行，运行结束后其代码/数据内存即被释放。因此**不得**把每个外置 ELF 动态生成一个 `App` 实例塞进 `AppRegistry` 冒充原生 Activity；那需要跨 `draw`/`event` 保活模块映射、保存模块全局状态，并在返回后保证不残留指向已卸载代码的函数指针，超出本轮边界。
- 正确路由：`AppRegistry` 只放宿主 Activity `appmgr`（和已有的 `elfrun`）。`Intent.target` 永远是内置宿主注册名（`"appmgr"`、`"elfrun"`、`"files"`），具体哪个外置包通过 `Intent.data`（模块应用层路径）和 `Intent.extra`（可选包 `id`）传递。
- 若架构师后续评估包装 `App` 代理（仅作 P1 预研，不在本轮实现）：代理 `App` 只能在用户显式确认事件中调运行接口，绝不能自动在 `create`/`resume`/`draw` 中执行 ELF；ELF 卸载后不得保留任何模块内函数/数据指针。

### 4.3 模块目录、路径与容量事实

- 模块目录：`ACT_MODULE_DIR` = `"/.act.data/modules/"`（应用层路径，`SD_MMC.open`、`sdExists`、`sdRemove`、`sdRename`、`sdMkdir` 直接用此形式，`SD_MMC` 自动补挂载点）；POSIX 接口（`opendir`/`stat`/`rename`/`unlink`/`open`）用 `String(ACT_FS_ROOT) + "/modules/"` = `"/sdcard/.act.data/modules/"`（`config.h` 中 `SD_MOUNT="/sdcard"`、`ACT_FS_ROOT="/sdcard/.act.data"`）。两条路径约定不得混用：POSIX 调用若误传 `/.act.data/...` 会操作到根文件系统相对路径导致失败。
- 接收到的 `IntentResult.data` 文件路径是应用层路径（`"/"` 开头、不带 `/sdcard`，见 `apps_files.cpp` `full = joinPath(s->cwd, en.name)` 与 `sshKeyLoadFile` 直接 `SD_MMC.open(path)`）。若需转 POSIX 路径，先判断是否已以 `SD_MOUNT` 开头再拼前缀，避免拼出 `/sdcard/sdcard/...`。
- 存量容量限制：`module.h` 的 `ACT_MODULE_MAX = 16` 被 `modulesScan()` 里 `.bin` 和 `.elf` **共享**（`s_mods[16]`，扫满即停）。如果目录里 `.bin` 较多，`.elf` 可能进不了 `modulesScan` 列表。
  - 本轮要求：`appmgr` 不依赖混扫的 `modulesScan` 作为唯一数据源，新增独立的 ELF 包扫描函数（如在 `module_elf` 或新 `app_pkg` 模块中实现 `appPkgsScan(AppPkgEntry* out, int max)`），只扫模块目录下 `.elf` 后缀文件（明确忽略 `.part`、`.bak` 和非 `.elf`），独立上限 `APP_PKG_MAX = 32`（`static_assert(APP_PKG_MAX >= 16 && APP_PKG_MAX <= 64)`）。保留 `ACT_MODULE_MAX = 16` 原值以免波及其他调用 `modulesAt` 的代码；安装/卸载/导入成功后同时调用 `modulesScan()` 保持 `elfrun` 老列表同步。

### 4.4 页面结构与功能

内嵌商店（见第 5 节）作为 `appmgr` 的子页/标签实现，因此 `App` 实例只注册 `appmgr` 一个。状态全部放在 `appMgrCreate()` `new` 出来、`appMgrDestroy()` `delete` 的实例结构体中（建议包含 `page`/`tab` 枚举、`list_sel`/`list_top`、当前选中包路径与 `id`、详情缓存 `ActPkgMeta` + 图标 200B + 校验状态、商店列表状态与状态提示 `String notice`、确认标志 `confirm_armed` 等）。`tickMs` 建议设为 `0`（或仅在有进度刷新需求时设非 0 并节流），不在 `draw` 里做网络下载或磁盘写事务。

1. 已安装列表页：
   - 顶部标题/标签切换「已安装」「应用市场」（可用 `uiTabs` 自定义两标签，注意 `apps_remote.cpp` 的 `uiTabs(c, modes, 3, (int)mode)` 字面量不能动，`appmgr` 自身没有该字面量限制）。
   - 每行显示：内嵌 40×40 图标（空间紧张时列表行高不足 40 可不画小图只在详情画，但行高若画 40px 图标需满足屏幕高度与列表布局不重叠；推荐列表用纯文字行 + 状态标记，详情页画 40×40 内嵌图标）、`name`（无元数据用文件基名）、`version`、文件大小 KB、右侧状态（`可运行` / `未封装` / `元数据坏` / `预检失败`）。
   - 顶部或操作区提供「从 SD 导入」「应用市场」入口；支持按键（BOOT/PWR 移动、PWR 双击或确认进详情）与触摸（`TAP` 选中/打开）。所有可触控框宽 ≥40、高 ≥20，`x+w <= 200`、`y+h <= 200`，固定尺寸加 `COMPONENT_ASSERT_TOUCHABLE(w, h)`；避免 `test_ui_bounds` 与 `boxesOverlap` 违规。
2. 详情页：
   - 展示 40×40 内嵌图标（无则 `uiIcon` 兜底）、`name`、`version`、`author`、`description`（多行截断或滚动）、文件大小、ABI、ELF 预检结果（调只读 `elfModuleInspectFile`，不分配可执行内存、不运行入口）。
   - 操作按钮：「运行」「卸载」（及更新提示，若商店索引已加载且同 `id` 远端版本/哈希不同则显示「更新到 x.y.z」）。未封装兼容条目也可运行/删除，但明确显示“未封装”。
3. 启动链路（二次确认 + 标准 Intent 回传，P0 强制）：
   - `appmgr` **不直接调用** `elfModuleRunFile`（避免绕过确认页，也保证运行入口只有 `elfrun` 一处）。点击「运行」先检查 `verified`（预检未过直接提示不可运行）；预检通过后调用：
     `mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgAppPath), IR_RUN_ELF)`（`IR_RUN_ELF = 5`）。
   - `elfrun` 现有 `onIntent` 收到带 `.elf` 路径的 `data` 会进 `ELP_DETAIL` 且 `from_list=false`，由 `elfrun` 负责“二次确认后才执行”。`appmgr` 检查 `startActivity` 返回值：为 `false`（未注册或栈满 `_n >= 6`）时在 `notice` 提示“无法打开运行页（页面栈已满）”。
   - 结果回传：`elfrun` 结果页在 BACK/TAP/确认时调用 `mgr.finish(IntentResult(0, s->summary.ok, s->summary.message))`（已有代码），`AppManager::finish` 会覆盖 `requestCode` 为发起时的 `IR_RUN_ELF` 并回调 `appmgr` 的 `onResult`。
   - `elfRunnerApp` 本身的 `onResult` 字段仍可为 `nullptr`（它是子 Activity，结果由父 Activity 接收）；**`appMgrApp` 的 `onResult` 必须非 nullptr**。测试静态断言 `App` 初始化表最后一项为回调函数名而非 `nullptr`。
   - `appmgr` 的 `onResult` 处理 `IR_RUN_ELF`：当 `r.data.length() > 0` 时把 `r.data` 作为运行摘要提示（如 `"上次运行: " + 摘要`），`r.data` 为空则视为用户未运行直接返回；两种情况都刷新包列表（不弹错误对话框阻断返回）。为避免 `r.ok==false` 时 `data` 为空导致失败无摘要，`elfrun` 在运行失败分支也应把错误摘要放进 `IntentResult.data`（例如 `mgr.finish(IntentResult(0, s->summary.ok, s->summary.message.length() ? s->summary.message : String("未执行或已取消")))`，或仅在确实执行过 `elfModuleRunFile` 的结果页传 `message`，未执行返回传空 `data`）。明确契约：**`data` 非空 = 已执行过的结果摘要，`data` 空 = 未执行取消**，这样 `appmgr` 区分取消与失败最简单可靠。
   - 注意 `elfrun` 的 `ELP_DETAIL` 按 BACK 且 `from_list==false` 时 `event` 返回 `false`，由 `AppManager::dispatch` 自动调 `finish(IntentResult())` 回传 `ok=false, data=""`，该默认行为天然满足上面的契约，无需特殊补丁。
4. 本地导入安装（标准 `IA_PICK_FILE` + 请求码）：
   - 点「从 SD 导入」执行：
     `mgr.startActivity(Intent(IA_PICK_FILE, "files", String(), ".elf"), IR_PICK_ELF)`。
     复用 `files` 已有的 `IA_PICK_FILE` 分支（`s_pickFilter = intent.extra`，`matchPickFilter` 用 `low.endsWith(ext)` 匹配，`".elf"` 精确匹配后缀，无需改 `files` 过滤逻辑，也不用改 `IntentAction`）。`IntentRequest` 末尾新增 `IR_PICK_ELF = 4`（不占用已有 `3`）。
   - `onResult` 收到 `IR_PICK_ELF`：
     - `!r.ok`：用户取消，直接忽略（不修改任何已安装文件、不清空选中项状态，可设 `notice = "已取消导入"`）。
     - `r.ok`：校验 `r.data` 是以 `/` 开头的应用层 `.elf` 路径、不含 `..` 路径段、不指向模块目录内目标文件自身（若源路径 == 目标规范路径 `ACT_MODULE_DIR + id + ".elf"`，直接做严格校验并提示“该包已在应用管理中，无需重复导入”，返回成功且不产生 `.part`）。
     - 校验源文件：大小在合法范围（`>= 52` 且 `<= STORE_MAX_PKG_BYTES` 默认 512KB，绝对不超过 `elfModuleInspectFile` 的 1MB 硬上限）、`.act.meta` 与 `.act.icon` 齐全且严格合法、`abi` 匹配、`elfModuleInspectFile` 通过。任一不满足 → 明确报错拒绝导入，不在模块目录留下文件。
     - 写入 `ACT_MODULE_DIR + id + ".elf.part"`（分块缓冲流式拷贝，如 1KB 缓冲，不整文件 `String` 拼接；同目录保证同一 FAT 文件系统内 rename 原子生效）→ 校验 `.part` 大小一致后执行原子替换 → 成功后 `modulesScan()` 并刷新列表，`notice` 提示“已安装/已更新 <name>”。
5. 卸载与更新（防误删 + FATFS 覆盖安全）：
   - 卸载：详情页点击「卸载」进入二次确认状态（显示包 `name` 和 `id`，文案“再确认一次删除应用”），二次确认后只删除模块目录内该条目的 `.elf` 文件（规范安装包即 `<id>.elf`；兼容条目只删其精确文件名，校验文件父目录等于 `ACT_MODULE_DIR` 且文件名不含 `/`、`..`），并顺手清理该 `id` 残留的 `.part`/`.bak`。**绝不删除用户当初导入来源的其他目录原始文件**（导入是复制进模块目录）。删完调用 `sdRemove`（应用层路径）并 `modulesScan()` 刷新；删除失败给出明确错误提示。
   - 同 `id` 更新（商店更新和本地重复导入共用一套提交函数）：FATFS/newlib 的 POSIX `rename` 在目标已存在时可能返回失败，直接先 `unlink` 旧文件再 `rename` 又会在 `rename` 失败时丢掉旧包。统一采用**同目录备份替换事务**：
     1. 新内容完整写入 `<id>.elf.part` 并关闭句柄，复检 `.part` 文件大小与预检通过。
     2. 若 `<id>.elf` 已存在：先把已存在的 `.bak` 残留清掉（如有），把 `<id>.elf` rename 为 `<id>.elf.bak`；失败则中止并清理 `.part`，旧包不动。
     3. 把 `<id>.elf.part` rename 为 `<id>.elf`；若这一步失败，立即把 `<id>.elf.bak` rename 回 `<id>.elf`（回滚），清理 `.part`，报错退出，保证旧版本仍在。
     4. 第 3 步成功后删除 `<id>.elf.bak`。
   - 扫描器只认 `.elf` 后缀且跳过以 `.` 开头或匹配 `.part`/`.bak` 结尾的文件（`.elf.part` 本身不以 `.elf` 结尾，天然不会被扫到；测试里仍显式加断言防回归）。启动时扫描若发现孤儿 `.part`/`.bak`：正常列表不显示；安装新事务开始前清理同名残留，或在设置/维护中提供清理，避免无限占 SD 空间。

## 5. 应用市场（Store）需求（P0）

### 5.1 承载形态

内嵌在 `appmgr` 内作为第二个标签/子页（推荐定案，不另建 `appstore` Activity）。好处：不占额外 `AppRegistry` 槽位，安装完成后直接刷新同一个包管理状态，跳转层级浅（Launcher → `appmgr` 内切标签 → `files` 或留在本页详情）。商店子页内发起下载/索引拉取全部属于 `appmgr` 内部行为，跨 Activity 行为只有去 `files` 选文件（`IA_PICK_FILE`）和去 `elfrun` 运行（`IA_OPEN`）。

### 5.2 仓库 `/store` 目录与 `index.json` 规范

仓库根目录新增 `store/`（随 GitHub 仓库同分支分发，路径即 URL 路径 `/store`）：

```text
store/
  index.json
  packages/
    <id>.elf        # 已内嵌 .act.meta 与 .act.icon 的完整 ELF（先 strip、再 objcopy 注入）
```

- 图标决策：图标已内嵌在 ELF 的 `.act.icon` 中，正式商店**不重复保存** `store/icons/<id>.bin`，`index.json` 也不设外链图标 URL 字段，避免两份图标不一致。商店远端列表在尚未下载该包前用内置 `IC_BOLT` 或 `IC_GITHUB` 占位图标，安装后详情与列表显示 ELF 内嵌图标。（若以后要为未安装列表加远端小图标，P1 再加可选字段，P0 不做。）
- `index.json` 格式（UTF-8 无 BOM，顶层 object）：

```json
{
  "format_version": 1,
  "packages": [
    {
      "id": "hello_demo",
      "name": "Hello Demo",
      "version": "1.0.0",
      "author": "activitized",
      "description": "示例 ELF 应用",
      "size": 12348,
      "sha256": "0123456789abcdef...(共64位小写hex)"
    }
  ]
}
```

- 字段与约束：
  - 顶层 `format_version`：整数，必须 `== 1`；`packages`：数组，元素个数 `0..STORE_INDEX_MAX_ITEMS`（默认 `64`）。允许空数组（客户端显示“商店暂无应用”，不是解析错误）。
  - 每个包必填字段：`id`（同 `.act.meta` 的 `id` 规则，数组内不允许重复 `id`）、`name`（同 meta 规则）、`version`（同 meta 规则）、`size`（整数，单位字节，`52 <= size <= STORE_MAX_PKG_BYTES`）、`sha256`（64 位 hex 字符串，脚本输出小写，解析端接受大小写并统一转小写比较）。可选 `author`、`description`（规则同 meta）。
  - **故意不提供自由 `url` / `path` 字段**：包文件下载 URL 由客户端固定按 `store/packages/<id>.elf` 相对规则拼接。这样恶意或被篡改的索引也无法让客户端去请求任意第三方 URL 或仓库内 `..` 路径，所有包的哈希与内嵌 `id` 都由索引固定字段约束。
  - 索引体积上限：`STORE_INDEX_MAX_BYTES = 32768`（32KB）。拉索引直接用 `httpsGetRaw`（不走 `httpGetCached` 的 24KB 缓存上限，避免 24~32KB 索引触发不同行为），超时默认 `STORE_INDEX_TIMEOUT_MS = 15000`（15s 可配）。

### 5.3 构建脚本 `tools/build_store.py`

脚本职责（纯 Python 标准库实现 ELF section 读取与哈希校验，不强制依赖 readelf；只有 `--inject` 模式需要 `objcopy`）：

1. `--inject <raw.elf> --meta <meta.json> --icon <icon.bin> -o store/packages/<id>.elf`（可选便捷模式）：调 `objcopy` 把 meta 与 icon 注入编译并 strip 后的 ELF，输出前校验没有重复节。
2. 默认打包/生成模式：扫描输入目录（参数 `--pkgs <dir>`，或读取 `store_src/<id>/` 清单）中的已注入 `.elf` 包，纯 Python 解析 ELF32 节头表提取 `.act.meta` 与 `.act.icon`：
   - 校验 `sh_type == SHT_PROGBITS`、无 `SHF_ALLOC`、节在文件边界内、无重复节。
   - 用 Python `json.loads`（配 `object_pairs_hook` 拒绝重复键）解析并执行与 3.3 节完全一致的字段白名单/长度/字符集/`abi == 1` 校验；图标必须恰 200B。
   - 计算 ELF 最终字节 `size = len(data)` 与 `sha256 = hashlib.sha256(data).hexdigest()`（小写）。
   - 原子写 `store/packages/<id>.elf`（写临时文件再 `os.replace`），再生成 `store/index.json`（`sort_keys=False`、`packages` 按 `id` 升序排序、UTF-8 无 BOM、`ensure_ascii=False` 或 `True` 均可但固件解析器都须支持——默认 `ensure_ascii=False` 直接存中文 UTF-8 省字节，`indent=2` 或紧凑格式均可，写完自读验证）。
   - 生成后自检：重新从磁盘读取每个 `store/packages/<id>.elf` 重算 `size` 与 `sha256`，并重新解析内嵌 `id`/`name`/`version` 与 `index.json` 对应字段逐一比对，不一致则非零退出且清理临时产物。若输出路径与 `index.json` 内 `id` 不一致直接报错。
3. `--check` 模式（CI 与测试用，只读不写文件）：重新计算仓库现有 `store/packages/*.elf` 与 `store/index.json` 的 `size`、`sha256`、元数据一致性，并检查 `store/packages/` 下是否存在未收录进索引的孤儿 `.elf` 或索引指向缺失文件。发现任何不一致返回非 0。`--check` 用纯 Python 完成，**没有安装 Xtensa 工具链的测试机也必须能跑通 `--check`**（工具链相关测试用已有的交叉编译环境检测，缺失时与 `test_elf_loader.py` 一样明确报错，不静默 skip）。

### 5.4 远端下载源与 gitproxy 前缀（含实测结论）

- 默认仓库参数：`owner = "fzsz-mrjiang32"`、`repo = "activitized-esp32"`、`ref = "main"`。可用编译宏 `STORE_GH_OWNER`、`STORE_GH_REPO`、`STORE_GH_REF` 覆盖编译期默认；市场设置子页可修改 `owner`/`repo`/`ref` 和代理模式/前缀，持久化到 NVS `Preferences` 的 `"store"` namespace（键名建议 `"owner"`/`"repo"`/`"ref"`/`"proxy"`），读写封装在 `appmgr` 实例或独立的 store 配置 helper 内，不新增全局变量。
- 直连原始 URL 规则：
  - 索引：`https://raw.githubusercontent.com/<owner>/<repo>/<ref>/store/index.json`
  - 包体：`https://raw.githubusercontent.com/<owner>/<repo>/<ref>/store/packages/<id>.elf`
- gitproxy 拼接规则（纯函数 `storeBuildUrl(proxyPrefix, rawUrl)`，结果必须确定且幂等）：
  1. 所有内部生成的 `rawUrl` 必须是 `https://raw.githubusercontent.com/...` 完整原始地址；若调用方传入非 `https://` 开头的 `rawUrl` 直接拒绝返回空串。
  2. `proxyPrefix` 归一化：trim 后为空串表示“直连”，直接返回 `rawUrl`。非空时必须以 `https://` 开头（拒绝 `http://`、`ftp://` 等）；拒绝前缀中包含 `raw.githubusercontent.com` 或已包含目标仓库完整文件路径（防止用户把一整条下载 URL 贴进前缀框）；去掉末尾所有 `/` 后补**恰好一个** `/`。
  3. 拼接：`finalUrl = normalizedProxy + rawUrl`。例如 `proxyPrefix = "https://gh-proxy.com/"` 时得到 `https://gh-proxy.com/https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/index.json`（代理域名后接完整带 `https://` 的原始 URL，这是 gh-proxy 系代理的标准用法）。
  4. 防重复加前缀：若传入的 `rawUrl` 已经以 `normalizedProxy` 开头，直接原样返回（幂等保护）；连续两次调用 `storeBuildUrl(p, storeBuildUrl(p, raw))` 必须与单次结果完全相同。所有函数出口校验最终字符串以 `https://` 开头且不以 `https://https://` 开头。
  5. 内置预设（P0 给 3 个固定选项 + 自定义输入）：
     - 「直连 GitHub」（`proxyPrefix = ""`）
     - 「gh-proxy（默认代理）」（`proxyPrefix = "https://gh-proxy.com/"`）
     - 「ghproxy.net（备用）」（`proxyPrefix = "https://ghproxy.net/"`）
     以及「自定义前缀…」（软键盘输入，长度上限 128 字节，过上述归一化校验才允许保存）。
- **本次编写环境实测结果（curl 访问本仓库 `main/README.md`）**：
  - `https://gh-proxy.com/https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/README.md` → **HTTP 200**（耗时约 1.4s），采用为默认代理前缀。
  - `https://ghproxy.net/https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/README.md` → **HTTP 200**（耗时约 1.2s），采用为内置备用代理前缀。
  - `https://ghfast.top/https://raw.githubusercontent.com/...` → curl 返回 `000`（本次连接未成功），**不设为内置默认前缀**（README 可提一句该服务未在本次实测通过，不作为推荐默认值）。
  - 直连 `https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/README.md` → **HTTP 200**。构建测试环境能直连，真机用户网络可能无法直连，所以保留直连和代理两种一键切换。
- 出厂默认与可用性声明：
  - 默认 `proxyPrefix = "https://gh-proxy.com/"`（gitproxy 模式），商店设置页第一项就是「下载源：gitproxy / GitHub 直连」切换（切换即清空索引缓存并重新拉取）。
  - 第三方代理可用性、限流策略和缓存 TTL 都会变，随时可能失效或返回旧索引。PRD 和 README 必须如实写明：代理只解决可达性，不保证长期可用；拉不到时先切回直连或换备用前缀。`ref` 除了 `main` 也允许填具体 commit SHA 或分支名（字符集限制 `[A-Za-z0-9._/-]`，禁止 `..` 与反斜杠；`owner`/`repo` 限制 `[A-Za-z0-9._-]+` 且不能为 `.`/`..`），填 commit SHA 可避免 CDN 缓存旧 `index.json`。
  - 信任边界写清楚：P0 的 `sha256` 写在同一个源拉取的 `index.json` 里，因此它能防止**包文件传输截断/损坏、包被单独替换或 CDN 包与索引缓存不同步**，但不能防止“攻击者同时替换索引和包”（因为索引本身没有数字签名）。所以 SHA-256 校验之外仍保留 ELF 内嵌 `id`/元数据校验与安装前用户确认，商店数字签名（Ed25519）列为 P1。

### 5.5 下载接口、大小上限与安装状态机

传输抽象（为了可测性与不依赖 Arduino 单测）：

- 核心安装流程依赖一个可注入的下载接口（例如纯 C++ 接口 `StoreDownloader` 或回调结构体，方法 `download(const char* url, uint32_t maxBytes, uint32_t timeoutMs, FileSink& sink, uint32_t& outHttpStatus, String/char* err)`）。单测注入假实现模拟各种响应，生产固件用真实 HTTPS 实现。生产代码**只接受 `https://` URL**（最终 URL 拼接处和 HTTP 重定向处双重检查），任何 `http://` 直接拒绝。
- 固件真实下载实现选择：
  - `index.json`：用 `httpsGetRaw(url, headers, body, &status, timeoutMs)`（接口已存在于 `src/httpcache.h`），要求返回 true 且 `status == 200`、body 非空且 `<= STORE_INDEX_MAX_BYTES`；如需带 `User-Agent: Activitized-ePaper` 可在 headers 传入。
  - ELF 包（推荐流式落盘）：参考 `src/audio.cpp` 的 `HTTPClient` + `WiFiClientSecure` 流式写法（`setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS)` 后手动跟随重定向，**最多 3 跳且每一跳 Location 必须以 `https://` 开头**，拒绝 `http://` 和 `//` 协议相对跳转或只允许 `https:` 补全后的 https），确认 `http.GET() == 200` 后才打开/写入 `<id>.elf.part`，从 stream 分块读入并写入 `.part`，同时累计 `receivedBytes` 并用 `ssh::Sha256::update()` 增量计算哈希，超过 `min(expectedSize, maxBytes)` 立即中止并清理。超时 `STORE_PKG_TIMEOUT_MS = 20000`（20s 可配）。
  - 备选简化实现（允许架构师选）：用 `httpsGetRaw` 把包读进内存再写 `.part`，但注意 `String` 在 ESP32 上分配 512KB 连续内存可能失败或挤占堆，若采用此方案必须把默认单包上限收紧到 `STORE_MAX_PKG_BYTES = 256 * 1024` 并在 RAM 不足时明确报错。**无论哪种方案，外部契约完全一致：大小上限默认单包 ≤512KB（宏 `STORE_MAX_PKG_BYTES = 524288` 可配，硬上限 ≤ `1024*1024` 与 `module_elf.cpp` 的 `kMaxElfFileBytes` 对齐）、校验未全过绝不 rename 到正式路径。** 本文默认以流式落盘为推荐实现。
- SHA-256 复用：直接复用 `src/ssh_crypto.h` 中的 `ssh::Sha256` / `ssh::sha256`（`src/ssh_crypto.cpp:89`）。已核实该文件只 `#include "ssh_crypto.h"` 和 `<string.h>`，注释明确“全部纯 C++，不依赖 Arduino / mbedTLS”，因此 x86 宿主机单测和 Xtensa 固件/QEMU 可直接编译同一份实现；测试侧用 Python `hashlib` 或 `openssl` 对照已知向量。
- `store/index.json` 大小与解析性能：索引列表解析时只为每个条目填充定长结构 `StoreItemMeta { char id[33]; char name[65]; char version[33]; char author[65]; uint32_t size; char sha256Hex[65]; }`（`description` 可仅存前 128~256B 用于详情预览或从已安装文件读；为控制 `64 * sizeof` 内存占用，`StoreItemMeta` 只保留 `id/name/version/author/size/sha256` 加 `desc[129]` 时总大小约 64×(33+65+33+65+4+65+129+...) ≈ 26KB，建议在 PSRAM/堆上用 `new` 分配数组放在 `appmgr` 实例指针里，`destroy` 时释放，不放栈上——主任务栈虽加大了，但避免几十 KB 局部数组更稳）。列表页只需 `id`/`name`/`version`/`size`/本地安装状态，详情字段按需展示。

严格安装状态机（任一步失败立即跳到统一清理出口）：

1. 准备：检查索引条目自身字段合法（`id`、`version`、`size`、`sha256` 格式）且下载 URL 拼出后以 `https://` 开头；确保 `sdReady()` 为 true，模块目录存在（不存在用 `sdMkdir` 逐级创建）。若当前状态提示区已有旧错误先清空，UI 显示当前阶段（“下载中…”→“校验中…”→“安装中…”）。
2. 去重快捷路径（可选但推荐）：若本地 `<id>.elf` 已存在，重新读取计算其 `sha256` 与 `size`，若与索引完全一致且内嵌元数据合法，直接提示“已安装相同版本（x.y.z），无需重复下载”并返回成功；若不一致（版本更新或文件被改过）继续下载覆盖流程。
3. 下载到 `.part`：目标临时文件固定为 `/.act.data/modules/<id>.elf.part`。若磁盘上已有旧 `.part` 先删除。下载过程写入失败（SD 满、I/O 错误）、HTTP 状态非 200（包括 301/302 超过 3 跳、跳到非 https、403 限流、404、5xx）、连接超时、下载字节数超出 `expectedSize` 或 `STORE_MAX_PKG_BYTES` → 判失败。
4. 关闭并落盘确认后核对大小：stat 实际 `.part` 字节数必须**严格等于**索引 `size`（同时也必须等于下载流收到的字节数）。不一致报 `STORE_ERR_SIZE_MISMATCH`。
5. 核对 SHA-256：流式累计的 SHA-256 与索引 `sha256`（64 hex 转 32 字节）逐字节比较，不一致报 `STORE_ERR_SHA256_MISMATCH`。
6. 内容预检与一致性核对：对 `.part` 做只读 ELF 预检（等价 `elfModuleInspectFile` 的校验规则，不执行入口）+ 严格元数据/图标解析（齐全、合法、`abi` 匹配、图标 200B）→ 内嵌 `meta.id` 必须等于 `index.id`、`meta.version` 必须等于 `index.version`、`meta.name` 必须等于 `index.name`。任一不符报对应明确错误（如“包内 id 与商店索引不符”）。
7. 提交：按 4.5 节的 `.bak` 备份替换流程把 `<id>.elf.part` 改名为正式 `<id>.elf`；成功后清理 `.bak`。
8. 收尾：调用 `modulesScan()`，刷新 `appmgr` 列表和商店条目的“已安装 / 可更新”状态，显示“安装成功”。

统一失败清理出口：关闭所有打开的文件句柄 → 删除 `<id>.elf.part` → 若事务已移动旧文件到 `.bak` 则执行回滚把 `.bak` 恢复为 `<id>.elf`，否则清理可能残留的 `.bak` → 保持原正式 `<id>.elf` 内容字节不变（首次安装失败则目录中不得出现 `<id>.elf`）→ 在 UI 显示具体失败原因（HTTP 码、大小不符、哈希不符、元数据不符、预检失败原因、SD 未挂载等）。**测试必须断言每次失败后 `*.part` 数量为 0、`*.bak` 数量为 0。**

## 6. Activity / Intent 合规需求（P0）

本轮所有跨 Activity 启动、文件选择、结果回传必须走标准接口，禁止新增跨 App 全局变量。同时本轮改动**不允许通过修改或删除旧测试断言来“让测试变绿”**（只允许新增断言和按规则追加新枚举）。

1. 标准 API 使用清单：
   - `appmgr` 拉起本地文件选择：`mgr.startActivity(Intent(IA_PICK_FILE, "files", String(), ".elf"), IR_PICK_ELF)`。
   - `appmgr` 拉起 ELF 确认运行页：`mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgPath), IR_RUN_ELF)`。
   - `appmgr` 返回 Launcher：本 Activity `event` 对未消费 `Event::BACK` 返回 `false`，交给 `AppManager::dispatch` 默认 `finish()`；不得直接 `mgr.pop()` 绕过结果回传（尤其 `appmgr` 自身也可能是被别的 Activity 用 `startActivity` 拉起的）。
   - `appmgr` 从子页返回时，若当前有子标签/详情页/设置页打开且未弹软键盘，可在 `event` 消费 `BACK` 退回列表页（与 `elfrun` 现有模式一致）；从顶层列表按 BACK 则不消费，走标准 `finish()`。若未来 `appmgr` 被其他 Activity 以非 0 `requestCode` 启动，BACK 不消费即可由 `AppManager` 自动回传 `IntentResult(0, false)`。
   - `files` 选择器已按标准回传 `mgr.finish(IntentResult(0, true, full))` 或 `IntentResult(0, false)`，无需改动其核心逻辑。
2. `src/intent.h` 改动白名单：
   - `IntentRequest` 保留 `IR_NONE=0`、`IR_PICK_KEY=1`、`IR_PICK_PUSH=2`、`IR_PICK_FILE=3` 数值绝对不变，在末尾追加 `IR_PICK_ELF = 4`、`IR_RUN_ELF = 5`。
   - `IntentAction` 本轮**不新增值**（复用 `IA_OPEN` 和 `IA_PICK_FILE`），因此现有 0..8 的数值与顺序不动。若架构师确有理由新增 `IntentAction`，只能追加在末尾并加 `static_assert` 锁定原值。
3. 请求码唯一性与范围编译断言：在 `intent.h` 或相关头文件加：
   ```cpp
   static_assert(IR_NONE == 0 && IR_PICK_KEY == 1 && IR_PICK_PUSH == 2 && IR_PICK_FILE == 3,
                 "existing IntentRequest values must not change");
   static_assert(IR_PICK_ELF > IR_PICK_FILE && IR_RUN_ELF > IR_PICK_ELF,
                 "IntentRequest values must be unique and appended");
   ```
   （若 `IR_*` 更多枚举加入，用 `constexpr` 数组在编译期检查两两不同值。）
4. `startActivity` 返回值必须检查：两个新调用点都要检查 `mgr.startActivity(...)` 的布尔返回值，失败时在界面提示，不得无反应。栈深预算：典型路径 Launcher → `appmgr` → `files`（深度 3）或 Launcher → `appmgr` → `elfrun`（深度 3），均低于 `AppManager` 的最大栈深 6；若用户先经设置页进 `appmgr`（Launcher → settings → appmgr）再跳 `files`（深度 4）仍安全。
5. 禁止跨 App 全局耦合：不新增 `g_xxx` 全局变量传递包路径、选中 id、导入模式、运行参数或商店列表；不把状态塞进 `s_` 文件静态全局供两个不同 Activity 共享（`files` 已有的 `static String s_pickFilter` 是 `files` 自己实例内使用的旧代码，本轮不改，也不仿照新增）。`test_intent.py::test_no_global_coupling` 扩充禁止符号列表，至少包含 `"g_appMgr"`, `"g_storePath"`, `"g_pendingPkg"`, `"g_selectedPkgId"`, `"g_importElfPath"`, `"g_elfRunResult"` 等命名模式，并可加通用正则扫描非白名单跨 App `extern` 全局（白名单仅保留 `g_powerOffReq`/`g_deepSleepReq` 等 `app.h` 已有的系统级电源请求标志）。

### 既有静态测试硬约束清单（实现前必读）

- `test_registry_and_launcher_decoupled`：`apps.h` 每个 `extern const App X;` 必须在 `registry.cpp` 中以 `&X` 注册；`apps_launcher.cpp` 不能出现 `&musicApp`/`&filesApp` 等硬编码指针。
- `test_unified_ui`：`apps_remote.cpp` 必须原样保留 `"uiTabs(c, modes, 3, (int)mode)"`；`apps_music.cpp` 的 `"uiTabs(c, names, 3, sel)"` 不动。
- `test_static.py::test_icon_enum`：`IC_COUNT == 42` 与枚举顺序锁死，不新增任何 `IC_*`；新 UI 复用 `IC_FOLDER`、`IC_BOLT`、`IC_GITHUB`、`IC_FILES`、`IC_SETTINGS` 等现有值。
- `test_static.py::test_ui_bounds`：所有 `uiOutlined`/`uiCard`/`CBox`/`fillRect`/`drawRect` 调用若前几个几何参数全是数字常量，`uiOutlined/uiCard/CBox` 必须满足 `w >= 40 && h >= 20` 且 `x+w <= 200, y+h <= 200`；含变量的调用仍需运行期保证不重叠、不越界、触控尺寸达标，推荐显式用 `CBox` + `uiValidBox`/`boxesOverlap` 或 `COMPONENT_ASSERT_TOUCHABLE` 自证，不得为了躲正则把越界常量拆成 `100+101` 之类写法。
- `test_layout_regressions`：`apps_remote.cpp` 必须保留 `"s->panel.add(s->connectBtn)"`，且 `CFG_H`/`CFG_GAP`/`CFG_Y0`/`CFG_BTN_Y` 满足 `cfg_y0 + 4*(cfg_h+cfg_gap) + cfg_h < btn_y`（即第 5 个字段底必须严格高于连接按钮顶）；`apps_music.cpp` 与 `main.cpp` 的防回归断言不触碰。
- `test_cstr_arg_guard`：`.kb.open(...)` 第 1、2 参数若是裸标识符（如 `title`、提示语 `String` 变量）必须写 `.c_str()` 或直接用字符串字面量，否则测试报错。
- `test_compile_error_guard`：源码不得有多字符字符常量（如 `'\r\n'`），不得使用 deprecated `server.available()`，`RemoteState` 结构体内 `Button*` 与 `String` 成员变量名不得重名，且保留 `adbPushRemoteBtn`、不得重新引入裸 `String adbPushRemote` 混淆命名（原代码用逗号声明 `String adbHost, adbPairCode, adbPushLocal, adbPushRemote;` 被测试特判排除，新增成员建议逐个单独声明且避免与按钮重名）。
- `test_brace_balance`：所有 `.cpp/.h` 花括号/圆括号/方括号数量平衡（注意字符串与注释里的括号也会剥离后计数，保持代码风格整洁）。
- `test_github_fix_present`：`apps_social.cpp` 的 `"跳过 key 名本身"`、`'"repo", 1'` 等字符串不得删改；商店/元数据 JSON 解析另写新文件，不去动 `apps_social.cpp` 或 `online.cpp` 的旧解析器。

## 7. 单元测试、集成测试、编译断言与反模式入库（P0）

### 7.1 代码分层要求（让真实单测成为可能）

必须把可测的纯逻辑抽成**不依赖 Arduino 的 C++17 模块**，源码只包含 `<stdint.h>`、`<stddef.h>`、`<string.h>`（以及可选的纯 C 数学/算法头），用指针+长度和定长数组，不用 `String`/`Serial`/`SD_MMC`/`Preferences`：

1. `src/auth_policy.h` / `.cpp`：SSH 认证决策纯函数（输入结构体含 `authMethod`、`hasKeyPath`、`keyLoaded`、`hasPassword` 等；输出 `USE_PASSWORD`/`USE_KEY`/`REJECT` 与错误码/原因码）+ ADB 配对码决策纯函数（`ADB_PAIR_DIRECT`/`ADB_PAIR_RUN`/`ADB_PAIR_INVALID`）。`apps_remote.cpp` 的 `rmStart`/`PH_CONNECTING` 前检查和 `adbPairSubmit`/键盘回调必须实际调用这些函数（由集成契约测试断言源码中确实调用，杜绝“测试测一套、线上跑另一套”）。
2. `src/act_meta.h` / `.cpp`：ELF section header 边界检查、`.act.meta`/`.act.icon` 提取、严格 JSON 解析与字段校验。纯函数接口接收 `(const uint8_t* buf, size_t len)`；固件侧另写薄文件包装按 seek/read 喂入或读入缓冲后调用。
3. `src/store_proto.h` / `.cpp`：URL 拼接与归一化（`storeBuildUrl`、索引/包路径拼接）、`index.json` 解析与条目校验、`sha256` hex 解析比较、下载结果判定（HTTP 状态、`receivedBytes` 与 `expectedSize`）、规范安装路径/`.part` 路径生成与路径安全校验（拒绝 `..`、绝对越界路径、非 `[a-z0-9_]` 的 id）。
4. 安装事务核心（放 `store_proto` 或独立纯 C++ 文件）：通过函数指针/抽象文件接口（`openWritePart`/`write`/`close`/`fileSize`/`rename`/`remove`/`exists`/`readRange` 或薄 VFS 表）执行 4.5/5.5 节的 `.part`→`.bak`→正式文件事务和回滚。这样：
   - 在 x86 宿主上把 VFS 适配到真实临时目录（POSIX `mkstemp`/`mkdir` 建测试沙盒），用真实文件读写测覆盖更新、断电式失败注入（回调模拟第 N 步返回失败）、`.part` 清理与旧包恢复；
   - 在固件上适配到 `sd*`/`rename`/`unlink`（注意 POSIX 路径前缀转换只在外壳适配层做一次）。

SHA-256 直接编译链接生产 `src/ssh_crypto.cpp`（已确认零 Arduino 依赖）。

### 7.2 编译断言（`static_assert`）

在固件与纯 C++ 头共用位置加编译期断言（编译失败即拦截）：

- 图标与元数据尺寸：`static_assert(ICON_BYTES == 200 && ICON_PX == 40 && ICON_STRIDE == 5)`（`icons.h` 只依赖 `<stdint.h>`，纯 C++ 可用；或在纯头定义 `ACT_ICON_BYTES = 200` 并断言与 `ICON_BYTES` 相等）、`static_assert(ACT_META_MAX_BYTES >= 128 && ACT_META_MAX_BYTES <= 8192)`。
- ABI 与格式版本：`static_assert(ACT_MODULE_API_VERSION >= 1u)`、`static_assert(ACT_META_FORMAT_VERSION == 1u)`。
- ELF 节常量：`elf_format.h` 补 `SHT_PROGBITS = 1`、`SHF_ALLOC = 0x2` 常量并 `static_assert` 与既有 `ShdrDisk` 大小 40 布局一致。
- 定长结构容量：`ActPkgMeta` 各 `char` 数组成员长度等于最大字节数 + 1（如 `id[33]`、`name[65]`、`version[33]`、`icon[200]`），用 `static_assert(sizeof(ActPkgMeta().id) == 33)` 等形式（或 `sizeof(((ActPkgMeta*)nullptr)->id)` 的常量表达式写法，C++ 标准合规写法用 `sizeof(std::declval<ActPkgMeta>().id)` 或直接对全局 `constexpr ActPkgMeta kEmpty{}` 取成员大小，由架构师写标准 C++17 合法形式）。
- 请求码与枚举范围：`IntentRequest` 旧值锁与新增值唯一性（见 6.3）；新增错误码枚举（`ActMetaErr`、`StoreErr`）均以 0 为 `OK` 且正数递增，设末尾哨兵 `*_ERR_COUNT` 并 `static_assert(*_ERR_COUNT > 1 && *_ERR_COUNT <= 64)`，另对关键错误码断言非负且在合法区间内、互不重叠（固件内部错误码与 `actelf::ElfError` 分开命名空间，不混值）。
- 缓冲区与容量上限：`STORE_MAX_PKG_BYTES >= 4096 && STORE_MAX_PKG_BYTES <= 1024u*1024u`、`STORE_INDEX_MAX_BYTES >= 1024 && STORE_INDEX_MAX_BYTES <= 65536`、`STORE_INDEX_MAX_ITEMS >= 4 && STORE_INDEX_MAX_ITEMS <= 128`、`APP_PKG_MAX >= 16`。
- UI 尺寸与布局：新页面固定按钮使用 `COMPONENT_ASSERT_TOUCHABLE(w, h)`（内部即 `static_assert`）；对 `constexpr` 布局坐标加 `static_assert(y0 >= 0 && y0 + rows * rh <= SCR_H && x0 + w <= SCR_W)`。
- 编译断言反例验证：测试脚本对故意违反上述断言的 `.cpp` 跑真实编译，必须编译失败（见 7.6 双向验证）。

### 7.3 单元测试（真实运行生产 C++ 代码，禁止 Python 假装单测）

**执行方式（强制）**：
- 编写 C++ 测试程序（如 `tests/native/unit_ext_main.cpp`，自带轻量 `CHECK(cond)` 断言宏，失败打印行号并非零退出，不用外部测试框架依赖），测试编译时直接 `g++ -std=c++17 -Wall -Wextra -O1` 把 `src/auth_policy.cpp`、`src/act_meta.cpp`、`src/store_proto.cpp`、`src/ssh_crypto.cpp` 等生产 `.cpp` 与测试 `main` 一起编译成 x86 可执行文件 `tests/out/native_ext_tests` 运行，断言退出码为 0 且输出用例计数达到下限。
- **同一份纯 C++ 测试核心**再用 Xtensa 交叉编译器交叉编译，在 `qemu-xtensa` 下运行（复用 `tests/elf/toolchain.py` 与 `tests/elf/harness_main.cpp` 的 QEMU 启动/超时/退出码基建；输出测试结果标记与统计，QEMU 非 0 退出或超时即失败），验证目标架构（32 位 Xtensa、小端、结构体对齐差异）下解析器与哈希结果一致。
- Python 测试脚本只负责：生成测试二进制夹具（构造合法/畸形 ELF 字节与 JSON 文件、用 `hashlib`/`openssl` 算期望值）、调用编译器与可执行文件、核对退出码与结果文件/输出标记。**禁止只在 Python 里用 `if` 重写一遍规则然后断言 Python 结果**，也禁止把源码字符串包含某个词当成单元测试通过（源码契约扫描可以另设，但不能顶替功能单测）。
- 全部新测试注册进 `tests/run_all.py` 的 `TESTS` 列表，并支持单独脚本运行（如 `python3 tests/test_ext_unit.py`、`python3 tests/test_ext_integration.py`）。与 `test_elf_loader.py` 一致：找不到交叉工具链或 `qemu-xtensa` 时**明确报错失败，不静默 skip**。

**必覆盖单元测试矩阵**：

A. SSH 认证决策矩阵（≥12 例，对生产纯函数断言）：
- `PASS` 且密码非空 → `USE_PASSWORD`（即使 `keyPath` 非空且 `keyLoaded=true`，只要用户选的是 `PASS` 就走密码）。
- `PASS` 且密码为空 → `REJECT`。
- `KEY` + `keyPath` 非空 + 私钥已加载 + 密码非空（两者都有）→ `USE_KEY`（绝不走密码）。
- `KEY` + `keyPath` 非空但私钥损坏/加载失败（`keyLoaded=false` / `type==NONE`）→ `REJECT`，断言返回值绝不等于 `USE_PASSWORD`。
- `KEY` + `keyPath` 为空 → `REJECT`。
- 模拟公钥被拒后的处理逻辑（`connectWithKey` 失败回调状态机/分支）→ 进入认证失败终态，密码连接调用计数为 0（这部分若网络客户端不便上 x86，则用纯函数状态转移表或薄封装函数把“是否允许回退密码”做成 `sshAuthMayFallbackToPassword()` 恒 false 的策略断言 + 源码断言 `connectWithKey` 失败后无 `connect(` 回退调用）。
- 取消文件选择结果处理（抽成纯状态更新函数 `sshKeyPickApply(state, ok, path)`）：`ok=false` → 状态前后逐字段相等（`keyPath`、`authMethod`、`pass` 均不变）；`ok=true` 但新私钥加载失败 → 原 `keyPath`/`authMethod` 保留、返回错误提示标志；`ok=true` 加载成功 → `keyPath` 更新、`authMethod=KEY`。
- 显式清除私钥函数：`keyPath` 清空、`authMethod` 变 `PASS`、返回持久化标记。
- NVS 迁移纯函数：无 `authMethod` 键且有 `key` → `KEY`；无 `authMethod` 且无 `key` → `PASS`；已有合法 `authMethod` → 原样保留。

B. ADB 配对码合法性（≥8 例）：
- `""` 与 `"   "`（trim 后空）→ `ADB_PAIR_DIRECT`。
- `"123456"`、`"000000"` → `ADB_PAIR_RUN`。
- `"12345"`、`"1234567"`、`"12a456"`、`"12345 "`（内嵌空格）→ `ADB_PAIR_INVALID`（且输出决策不是 `DIRECT`）。
- 用带调用计数的假函数包装提交函数，断言 `INVALID` 时配对函数和 5555 连接函数调用次数均为 0，`DIRECT` 时配对函数 0 次连接函数 1 次，`RUN` 成功路径配对 1 次再连接 1 次（若包装含 Arduino 依赖，则将分支骨架放纯函数返回动作码，UI 按动作码执行并做源码契约断言）。

C. 元数据与 ELF 节解析及边界（≥30 例，正负向都要有）：
- 正向：合法 `meta+icon` 完整解析所有字段与 200B 图标逐字节相等；缺省可选字段时默认值正确；中文 UTF-8 `name`/`author`/`description` 正确解析；`\u4f60\u597d` 与代理对（如 emoji 码点）转 UTF-8 正确（或按设计拒绝非 BMP 代理对并在测试中固定该行为，默认支持合法代理对）；JSON 在 `sh_size` 末尾结束、后面紧跟非 NUL 字节（例如紧跟 ELF 下一节数据）也能正确按长度解析，证明不依赖 NUL 结尾。
- 裸 ELF（两节都无）→ 返回特定 `META_NO_EMBED` 状态（供运行层区分裸 ELF 与损坏元数据）；只有 meta 无 icon / 只有 icon 无 meta → 部分缺失状态。
- 截断与边界：`shoff` 超出文件尾、`shnum` 乘法溢出或 `shnum*40` 超界、`shentsize != 40`、`shstrndx >= shnum`、`.shstrtab` 超界或无结尾 NUL、`sh_name` 指向 `.shstrtab` 末尾外、`.act.meta` 的 `sh_offset+sh_size` 超出文件尾、`sh_size == 0` 或 `> 2048`、同名 `.act.meta` 节重复、`.act.icon` 为 199B/201B/0B、节 `sh_flags` 含 `SHF_ALLOC` → 全部拒绝并返回对应错误码。
- JSON 与字段负例：空串、只截到一半、尾部多 `{}`、非法 UTF-8 序列、字符串含裸控制字符 `0x01`、重复键 `"id"` 出现两次、带 BOM、数字 `"format_version": 1.0` 或 `01` 或 `"1"`；`format_version=2`；`id` 为空、单字符 `"a"`、33 字符、含大写、含 `-`、含 `/`、`\`、`..`、内嵌 `\u0000`；`name` 空串或 65B；`description` 257B；`entry` 为 `"main"`；`abi` 为 `2`；`icon` 为 `"http://x/y.bin"`。
- Fuzz 冒烟：对一个合法带元数据 ELF 缓冲区做**所有前缀长度截断**遍历（每个截断长度调用解析器，要求不崩溃、不越界读，开启 `-fsanitize=address,undefined` 跑 x86 单测更佳，若环境支持 ASan/UBSan 必须开启），另加 ≥2000 次固定随机种子的字节突变，断言解析器不崩且只有返回成功时输出字段全部满足约束。

D. 商店索引 JSON 解析与字段校验（≥12 例）：
- 正常 0 项与多项；索引字节数超 32KB 拒绝；`packages` 缺失/非数组拒绝；条目数 >64 拒绝；`id` 非法或数组内重复 `id` 拒绝；`size` 为负数、`0`、超 `STORE_MAX_PKG_BYTES`、浮点或字符串拒绝；`sha256` 为 63/65 位、含非 hex 字符拒绝；含未知额外字段忽略通过；`ensure_ascii=False` 的中文 description 正常解析。

E. URL 拼接与路径安全（≥15 例）：
- 直连（`proxy=""`）得到原始 `https://raw.githubusercontent.com/...`。
- `"https://gh-proxy.com/"` 与 `"https://gh-proxy.com"`（无尾斜杠）与 `"https://gh-proxy.com///"`（多尾斜杠）输出**完全相同**的合法 URL。
- 防重复前缀幂等：`build(p, build(p, raw)) == build(p, raw)`；`raw` 已以 `p` 开头时原样返回。
- 拒绝 `http://gh-proxy.com/`、`ftp://...`、包含 `raw.githubusercontent.com` 的代理前缀（如误把完整下载 URL 当代理前缀）；拒绝非 https 的 `rawUrl`。
- `owner`/`repo`/`ref`/`id` 注入测试：含 `..`、空格、`?`、`#`、换行、`@` 等非法字符时拒绝拼接，拼出的 URL 不含路径穿越段。`.part` 目标路径只能是 `/.act.data/modules/<合法id>.elf.part`，对恶意 id 永远拼不出文件路径。

F. SHA-256 与大小校验（≥8 例）：
- 用 RFC/FIPS 标准向量（空串、`"abc"`、`"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"` 及百万 `'a'` 分块 `update`）断言 `ssh::Sha256`/`ssh::sha256` 输出与 `hashlib` 预生成 hex 完全一致。
- 正例大小+哈希匹配通过；少 1 字节（截断）、多 1 字节、大小相等但改 1 bit、索引 `sha256` 全对但 `size` 写错 → 分别返回大小错误与哈希错误，安装提交函数未被调用。

### 7.4 集成测试（真实交叉编译 + QEMU 执行 + 文件事务闭环 + Intent 路由）

1. 交叉编译 → 注入元数据/图标 → 解析与真实执行：
   - 复用 `tests/elf/toolchain.py` 定位工具链，交叉编译一个新测试模块 `tests/elf/modules/mod_meta_app.c`（导出 `act_module_entry`，使用 `arg_view` 读取参数并影响返回值、调 `log_write` 写固定标记、调 `host_mix` 返回可复算结果，含已初始化全局变量和 `.bss`）。
   - 先 strip，再用 `tools/build_store.py`（或其封装的 objcopy 步骤）注入 `.act.meta`（含中文 name）与 `.act.icon`（生成非全 0/全 1 的特定 200B 图案便于逐字节比对）。
   - Python 检查 `readelf -S` 两节为 `PROGBITS` 且无 `A` 标志，且两节区间不落在任何 `PT_LOAD` 的 `p_offset..p_offset+p_filesz` 内。
   - 在 `qemu-xtensa` 中用现有 ELF 加载 harness 加载**注入后的最终 ELF**，断言 `elfLoad` 成功、`act_module_entry` 真实执行返回预期值、宿主日志标记正确、卸载后内存无泄漏/哨兵未破坏（复用 `test_elf_loader.py` 的统计与哨兵断言）。
   - 用宿主 x86 编译的生产 `act_meta.cpp`（以及交叉编译到 `qemu-xtensa` 跑的版本）解析同一个最终 ELF 文件字节，断言解析出的 `id`/`version`/`name` 与注入 JSON 一致、200B 图标与源 `icon.bin` `memcmp == 0`。
   - 另测对注入后的 ELF 再执行 `strip --strip-debug` 后两节仍存在、哈希对应新字节重算后元数据不变。
2. 模拟安装 / 导入 / 启动 / 卸载 / 更新闭环（宿主 x86 文件事务 harness + QEMU 执行结合）：
   - 在宿主临时目录模拟 `/.act.data/modules`：导入合法包 A → 生成规范 `<id>.elf` 且无 `.part`/`.bak` → 从该目录读取并用 `elfModuleInspectFile` 对应的核心预检通过。
   - 导入同 `id` 新版本（改 `version` 与代码返回值）→ 覆盖安装后新哈希生效、旧 `.bak` 消失；随后用 QEMU 对更新后的 ELF 跑 `act_module_entry` 确认执行的确实是新版机器码。
   - 故障注入更新：在写入 `.part` 中途、`.elf`→`.bak` 之后、`.part`→`.elf` 时分别注入失败 → 断言旧版 `<id>.elf` 字节哈希与更新前完全一致、目录里 `.part` 和 `.bak` 数量为 0。
   - 卸载：删除 `<id>.elf`，其他已装包字节不变；模拟被卸载的源文件是 SD 上其他目录的原始文件时，原始源文件仍存在。
   - 导入路径自指向：从 `ACT_MODULE_DIR/<id>.elf` 自身重复导入，不产生 `.part`、不破坏文件、返回幂等成功提示。
3. 应用市场假下载器 / 模拟响应注入（不依赖外网，不篡改生产 HTTPS 约束）：
   - 通过第 5.5 节的 `StoreDownloader`/VFS 接口注入可编程假实现，分别模拟 GitHub 直连 URL 与 gitproxy URL 形态（假下载器记录每次请求 URL，断言请求 URL 与当前代理配置拼接结果一致）。
   - 场景至少覆盖 14 种：
     a) 正常 200 完整包 → 安装成功，正式文件哈希等于索引 `sha256`，无 `.part`。
     b) HTTP 404、HTTP 403（限流）、HTTP 500 → 拒绝安装，无文件残留。
     c) 302 跳转到合法 `https://` 且最终 200 → 跟随成功；302 跳转到 `http://` 明文地址 → 拒绝安装；连续 4 跳重定向 → 拒绝。
     d) 连接超时 / 下载中途断开（只给一半字节，HTTP 状态仍报 200）→ 大小不符拒绝，`.part` 清理为 0。
     e) 字节数等于索引 `size` 但内容篡改 1 bit → SHA-256 不符拒绝。
     f) 包 SHA-256 与 size 都对（测试用真实哈希造包），但内嵌 `.act.meta` 的 `id` 与索引 `id` 不同 → 拒绝。
     g) 索引 `version` 与内嵌 `version` 不一致、内嵌缺图标、内嵌 `abi` 错、ELF 预检失败（把正常元数据套在一个坏 ELF 头上）→ 均拒绝。
     h) 返回损坏 `index.json`（非 JSON、缺 `packages`、超 32KB、重复 `id`）→ 不进入包下载，请求计数中断言只拉了索引没拉包。
     i) 目标 `<id>.elf` 已存在旧版且哈希正常时，新版下载哈希错误 → 旧版 `<id>.elf` 哈希逐字节未变，目录 `.part`/`.bak` 均为 0。
     j) SD 未就绪（VFS 报未挂载）→ 直接失败，不发网络下载请求（请求计数 0）。
   - 每次用例结束统一断言沙盒目录不存在任何 `*.part` 和 `*.bak` 残留。
   - 严禁为了接本地 `http://127.0.0.1` 测试服务器而在生产下载器里放宽 HTTPS 限制；若另写本地 HTTP 服务测 Python 工具链，只能测 Python 侧或测试专用替身，不触碰固件传输层。
4. 标准 Intent 路由集成测试（模型 + 真实源码契约双层）：
   - 复用并扩展 `tests/test_intent.py` 的 `FakeManager`（它的 `finish` 会把 `requestCode` 覆盖为栈上保存的 `rc`，与 `manager.cpp` 一致），建 `launcher`、`appmgr`（带 `onIntent` 与 `onResult`）、`files`（模拟 `IA_PICK_FILE` 选择/取消回传）、`elfrun`（模拟结果页 `finish`）：
     - 测 `appmgr` 发起 `IR_PICK_ELF` → `files` 选中 `.elf` → `appmgr.onResult` 收到 `requestCode == IR_PICK_ELF` 且 `data` 为应用层路径 → `appmgr` 完成导入状态更新；
     - 测 `files` 取消 → `appmgr.onResult` 收到 `ok=false` → 已安装列表与原状态不变；
     - 测 `appmgr` 发起 `IR_RUN_ELF` → `elfrun` 确认后返回 → `appmgr.onResult` 收到 `IR_RUN_ELF` 与摘要且栈深回到原值；
     - 测 `startActivity` 目标未注册或栈满返回 `false` 时，`appmgr` 提示错误而不改内部页面状态。
   - 由于 Python `FakeManager` 只是模型，必须同时加**生产源码契约断言**与 **C++ 侧断言**：
     - 源码契约：`appmgr.cpp` 中存在 `mgr.startActivity(Intent(IA_PICK_FILE, "files"` 与 `IR_PICK_ELF`、`mgr.startActivity(Intent(IA_OPEN, "elfrun"` 与 `IR_RUN_ELF`，`appMgrApp` 初始化中 `onIntent` 非 `nullptr`、`onResult` 非 `nullptr`；`appmgr.cpp` 中不出现 `elfModuleRunFile(`（强制运行必须经 `elfrun` 确认页）。
     - 反全局耦合：扩展 `test_no_global_coupling` 禁用新耦合全局名，且断言 `appmgr` 与 `files`/`elfrun` 间没有 `extern` 状态传递变量。
     - 跑通原有 `test_intent.py` 与 `test_static.py` 全量旧断言（含 `"uiTabs(c, modes, 3, (int)mode)" in src("apps_remote.cpp")`、`"s->panel.add(s->connectBtn)"`、布局公式、`IC_COUNT == 42`、注册表 `&X` 等）。

### 7.5 不合规现象典型入库（文档 + 机器可执行样本）

必须新增专门反模式文档 **`docs/antipatterns.md`**，以及机器可读样本目录 **`tests/antipatterns/`**。

`docs/antipatterns.md` 的每个条目按固定五段写：编号与名称 / 典型代码片段 / 后果与根因 / 正确写法 / 对应拦截测试（`rule_id` 或测试函数名）。至少收录以下条目（前 3 条标注为**本仓库历史真实代码**并注明文件与本轮修复）：

| 编号 / `rule_id` | 典型反例 | 类型 |
|---|---|---|
| AP-01 `auth_cancel_clears_key` | `s->keyPath = r.ok ? r.data : "";`（历史真实，`apps_remote.cpp` 原 790 行） | 行为 + 源码规则 |
| AP-02 `ssh_silent_pass_fallback` | `if (keyPath.length() && keyLoaded) connectKey(); else connectPass();` 及 `key.type != NONE` 不满足时落入密码分支（历史真实，`PH_CONNECTING` 逻辑） | 行为 + 源码规则 |
| AP-03 `adb_code_silent_truncate` | `if (s->adbPairCode.length() < 6) s->adbPairCode = "";`（历史真实，`apps_remote.cpp` 键盘回调） | 行为 + 源码规则 |
| AP-04 `cross_app_global` | `extern String g_selectedPkgPath;` / `g_selectedSshKeyPath`（历史全局耦合模式）在 `appmgr`/`files` 间传路径 | 源码规则 |
| AP-05 `bypass_activity_api` | 绕过 `mgr.startActivity` 直接调用其他 Activity 内部函数，或在 `appmgr` 中直接调 `elfModuleRunFile` 跳过确认页/不改状态机 | 源码规则 |
| AP-06 `double_reloc` | 同时按 `PT_DYNAMIC`（`DT_RELA`/`DT_RELASZ`）和遍历 `SHT_RELA` section 头对同一批 `R_XTENSA_RELATIVE` 做两次 `*P += load_bias` | 源码/构造行为样本（对同一段重定位应用两次策略的坏实现必须被测试判错） |
| AP-07 `scan_auto_exec` | 在 `modulesScan` / 列表刷新 / `onIntent` 里直接调用 `elfModuleRunFile` 自动执行刚扫到的 `.elf` | 源码规则 |
| AP-08 `exec_in_psram` | 用 `MALLOC_CAP_SPIRAM` 分配可执行段或在内部 RAM 不足时回退 PSRAM 存放代码并跳转 | 源码规则 |
| AP-09 `unverified_download_commit` | 不看 HTTP 状态、不比 `size` 与 `sha256` 就把响应直接写进正式 `<id>.elf`（或先删旧正式文件再下新包） | 行为 + 源码规则 |
| AP-10 `part_file_leak` | 下载失败或校验失败 `return` 时不删 `.part`；或临时文件名以 `.elf` 结尾导致被扫描器当正式模块列出 | 行为 + 源码规则 |
| AP-11 `ui_invalid_box` | 常量坐标重叠、`x+w > 200`/`y+h > 200`、触控按钮 `39x20` 或 `40x19` 小于 40×20；或故意把越界字面量写成 `99+2` 规避扫描 | 坐标/布局规则（含 `COMPONENT_ASSERT_TOUCHABLE` 编译断言） |
| AP-12 `nul_overread_and_fake_unit` | 对非 NUL 结尾的 `.act.meta` 节数据直接 `strlen`/`strstr`；或用 Python 重写一份规则自测冒充 C++ 单测；或为本地测试给生产下载器开 `http://` 后门 | 文档警示 + 结构/接口契约测试（如对非 NUL 数据后紧跟可执行字节调用解析器验证不越界；源码扫描新增模块不含 `http://` 直连白名单外 URL 拼接放行） |

`tests/antipatterns/` 目录结构（推荐定案，架构师可微调文件名但保留双向机制）：

```text
tests/antipatterns/
  cases.json                 # 机器可读清单：每条 {id, rule_id, kind(source|behavior|compile), file, expect:"reject"}
  source/                    # 典型违规源码片段（.snippet 或 .cpp.txt，逐条独立文件，勿拼成大杂烩）
    auth_cancel_clears_key.snippet
    ssh_silent_pass_fallback.snippet
    ...
  compile_fail/              # 故意触发 static_assert 失败的 C++ 翻译单元
    bad_icon_bytes.cpp       # static_assert(ACT_ICON_BYTES == 201, "icon bytes must be 200") 或直接违反生产常量约束
    bad_intent_req.cpp       # 静态断言 IR_PICK_ELF == IR_PICK_FILE（与唯一性断言冲突）
    bad_touch_box.cpp        # static_assert(::touchableSize(39, 20))（应失败）
  compile_pass/              # 对照组：同样结构但参数合规，必须编译成功（证明上面失败是断言生效而非语法写错）
    ok_icon_bytes.cpp
    ok_touch_box.cpp
```

**双向验证测试 `tests/test_antipatterns.py`（必须双向都跑，缺一不可）**：

1. 方向 A：反模式样本必须被拦截（证明检查器/测试不是摆设）：
   - 源码规则检查器做成可复用 Python 函数 `scan_source_text(text) -> list[rule_id]`：对 `cases.json` 中每个 `kind == "source"` 样本**逐个文件单独喂入**检查器，断言返回的 `rule_id` 集合包含该样本声明的 `rule_id`（不允许只断言“返回非空”，防止检查器把别的问题张冠李戴）。
   - 行为反例做**变异体（mutant）验证**：在测试脚本内实现带明确标注的“坏策略函数”（例如 `bad_auth_decide` 在 `keyLoaded=False` 时返回 `USE_PASSWORD`、`bad_pick_apply` 取消时清空 `keyPath`、`bad_pair_decide` 把 5 位码归成直连、`bad_store_commit` 不校验 sha 直接提交）——把 7.3 节同一套测试断言函数跑在这些坏实现上，断言**测试断言抛出失败/返回失败计数 > 0**；跑在生产 C++ 编译出来的对应逻辑上则必须全部通过。这样直接证明“单测能抓住这些典型反模式”，而不是只测好代码自嗨。
   - 编译期反例：对每个 `compile_fail/*.cpp` 调真实 `g++ -std=c++17 -c`（或交叉编译器）编译到临时目录，断言返回码**非 0**且 stderr 含 `static_assert` 或预期断言消息关键字；同时编译所有 `compile_pass/*.cpp`，断言返回码**为 0**。正反对照同时存在，杜绝“文件里少个分号所以编译失败也算通过”的假阳性。
2. 方向 B：当前生产代码零违规：
   - 同一套 `scan_source_text` 规则扫描生产代码（`src/`、`include/` 全部 `.cpp/.h`）必须返回 0 违规。
   - 对历史规则中本轮明确禁止的生产写法（如 `s->keyPath = r.ok ? r.data : ""`、`s->adbPairCode.length() < 6) s->adbPairCode = ""`）在 `apps_remote.cpp` 中必须已不存在；对 AP-04/AP-05/AP-07/AP-08 等通用规则直接全量扫 `src/` 零命中（注意现有 `modulesScan`/`elfrun` 本就不自动执行，规则写成精确模式避免误伤注释——扫描器需先剥离 `//` 与 `/* */` 注释，或者明确规则只匹配代码行；剥离注释时不得把字符串字面量里的内容误删成违规或漏判）。
   - 将 `test_antipatterns.py` 加入 `tests/run_all.py` 的 `TESTS`。

## 8. README 更新与去 AI 味（P0）

本轮只规定 README 的更新要求与文风验收（实现阶段执行，本 PRD 不改 README）。根目录 `README.md` 需要改的地方：

1. 修正过时信息：
   - 「桌面与输入」中“3×3 分页 Launcher（19 个应用）”改为真实数量（加入 `appmgr` 后为 20 个内置桌面图标加原有计数要按 `launcher=true` 实际数核对，当前代码是 20 个，加 `appmgr` 后是 21 个，写“21 个内置入口（含应用管理）”或直接写当前准确数字，不要手算错）。
   - 「SD 卡文件」表里 `/icons.bin` 的 `42×2000 = 8400 字节` 是笔误，顺手改成 `42×200 = 8400 字节`；补上 `/.act.data/modules/<id>.elf`（外置应用安装位置）与商店配置说明。
   - 「原生 ELF 模块（实验性）」更新为标准外置 ELF 格式说明，说明裸 ELF 仍可运行但正式安装/商店要求内嵌元数据与图标。
2. 必须写清的技术内容（保留命令与路径）：
   - ELF 内嵌规范：`.act.meta`（UTF-8 JSON，字段表与长度限制）与 `.act.icon`（40×40 1-bit MSB、200 字节、非 `SHF_ALLOC`、不进 `PT_LOAD`），入口 `act_module_entry` 与 `abi=1` 不变。
   - 打包命令：先 `strip` 再 `xtensa-esp32s3-elf-objcopy --add-section .act.meta=meta.json --add-section .act.icon=icon.bin` 的完整可复制命令，说明为什么用 objcopy（避开 `--gc-sections`）。
   - 商店构建步骤：如何准备包、`tools/build_store.py` 生成 `store/index.json` 与 `store/packages/<id>.elf`、以及 `python3 tools/build_store.py --check` 自检命令。
   - 应用管理器用法：Launcher「应用」与设置页入口、列表/详情、二次确认运行、从 SD 导入（`IA_PICK_FILE`）、卸载与更新规则、裸 ELF 兼容行为。
   - 应用市场与 gitproxy 用法：默认 GitHub 仓库与 `/store` 路径、直连与 `https://gh-proxy.com/` / `https://ghproxy.net/` 代理切换、自定义代理前缀格式（只填 `https://代理域名/`，不要带仓库文件 URL）、自定义 `owner/repo/ref` 与填 commit SHA 避开缓存、大小/SHA-256/内嵌 `id` 校验规则。
   - SSH 认证规则：显式密码/私钥切换、当前生效方式显示位置、选定私钥绝不回退密码、取消选择保留原私钥、如何清除私钥回密码、仅支持未加密 Ed25519/RSA PEM 的现有限制；ADB 配对码“6 位数字或留空直连 5555”。
   - 真实限制与信任边界：第三方代理可用性不保证、索引内 `sha256` 不能替代数字签名（防包传输损坏与单独替换，不防索引和包一起被换）、密码仍明文存 NVS、无 MMU 下只能运行可信来源模块、执行完即卸载不驻留。
3. 文风要求（humanizer 原则在中文技术 README 的落地）：
   - 像一个工程师写给同好用：句子长短交错，直接写“怎么用、放在哪、跑不通会怎样”。允许写“PSRAM 跑不了代码”“代理挂了换直连”“密码是明文存的”这种大白话，不端着，也不喊口号。
   - **禁用词/句式清单**（写入自动检查）：`无缝`、`赋能`、`强大`、`总而言之`、`值得注意的是`、`旨在`、`致力于`、`打造`、`助力`、`极大地`、`众所周知`、`不仅`（与“而且”连用排比）、`不是……而是……`（正则 `不是[^。\n]{1,30}，?而是`）、`随着`（开头套话）、`值得一提的是`。
   - **排版与修辞限制**：不用 emoji（含 `✅` `🚀` 等符号）；不使用中文破折号 `——`（改为逗号、句号或直接拆成两句）；避免密集加粗（每个自然段 `**` 加粗标记对数 ≤ 2，普通说明段落尽量 0 加粗，路径和命令用反引号而非加粗）；不写三句一组的机械排比，不写空洞的“挑战与展望”式总结，结尾不需要“总而言之”。
   - 保留具体的代码块、表格和真实报错说明，别为了“去 AI 味”把技术参数删成散文。
4. README 文风自动检查测试（建议放 `tests/test_readme_style.py` 并挂入 `run_all.py`，防回潮）：
   - 扫描整个根 `README.md`：断言不含上面禁用词表和 `不是…而是` 正则，不含 Unicode emoji 区间字符（`U+1F300–U+1FAFF`、`U+2600–U+27BF` 等），`——` 出现次数为 0，每个自然段内 `**` 出现次数 ≤ 4（即最多 2 对加粗）。
   - **正向内容反向断言**：同时断言 README 包含 `.act.meta`、`.act.icon`、`ICON` 或 `200`、`objcopy --add-section`、`store/index.json`、`tools/build_store.py`、`sha256`、`gh-proxy.com` 或 `ghproxy` 相关配置说明、`IR_PICK` 或导入说明、SSH 显式认证/不回退说明。这样防止有人用“全删光”的方式通过文风检查。

## 9. 需求池（Requirements Pool）

### P0（本轮必须完成，验收不过即不合规）

| ID | 需求 | 核心验收点 |
|---|---|---|
| P0-1 | SSH 显式认证与私钥状态修复：新增 `authMethod` 持久化与迁移，纯函数决策，取消保留原私钥，新私钥失败保留原配置，显式密码切换与清除私钥入口，label 标明生效方式 | 私钥损坏/加载失败只报错绝不落密码；公钥被拒不回退密码；保留 `uiTabs(c, modes, 3, (int)mode)`、`connectBtn` 与布局公式 |
| P0-2 | ADB 配对码规则：非空必须 6 位数字，空为显式直连，非法明确报错不清空直连，标题/提示写明 | 非 6 位数字时 `adbPairWifi`/`connectAdb` 调用 0 次；单位数字矩阵全过 |
| P0-3 | ELF 内嵌标准 `.act.meta`（UTF-8 JSON ≤2048B）+ `.act.icon`（200B）规范、纯 C++ 严格解析器 `act_meta`、非 `SHF_ALLOC` 节头读取、分级兼容/拒绝策略、`objcopy --add-section` 标准打包与 `examples/elf_module` 示例更新 | 裸 ELF 兼容运行；管理器导入与商店强制齐全合法；objcopy 注入后节无 `A` 且 QEMU 执行与预检正常 |
| P0-4 | 应用管理器 `appmgr`：标准 Activity 注册进 Launcher（slot 20、`IC_FOLDER`、`launcher=true`）并保留设置入口；列表/详情/内嵌图标/状态展示；经 `elfrun` 二次确认启动；SD 导入、卸载二次确认、同 `id` 更新与 `.bak` 回滚、独立 ELF 扫描容量 `APP_PKG_MAX` | `appmgr` 不直接调 `elfModuleRunFile`；不伪造外置 `App*`；导入/更新/卸载后无 `.part`/`.bak` 残留；覆盖失败不丢旧包 |
| P0-5 | 应用市场：内嵌 `appmgr` 子页；仓库 `store/index.json` + `store/packages/<id>.elf`；`tools/build_store.py` 生成与 `--check`；GitHub 直连与 gitproxy 前缀可配（默认 `https://gh-proxy.com/`，备用 `ghproxy.net`，NVS 持久化与编译宏默认覆盖）；仅 HTTPS 下载；HTTP 200+size+SHA-256+ELF 预检+内嵌 id/version/abi 校验；`.part` 原子提交与失败全清 | `build_store.py` 篡改包后 `--check` 非零退出；14 类网络/校验故障注入全部拒绝且无残留；默认代理与直连 URL 拼接实测正确 |
| P0-6 | Activity/Intent 全链路合规：`IR_PICK_ELF=4`、`IR_RUN_ELF=5` 末尾追加不改 1/2/3，`IA_PICK_FILE`+`extra=".elf"` 导入，`onResult` 回传闭环，检查 `startActivity` 返回值，零新增跨 App 全局变量 | 原 `test_intent.py`/`test_static.py` 断言零删改通过；`onResult` 非空；新旧路由测试全过 |
| P0-7 | 单元测试（生产纯 C++ 在 x86 `g++` 真跑 + `qemu-xtensa` 复跑）与集成测试（交叉编译注入执行、安装事务与故障回滚、市场假下载器、Intent 路由）接入 `run_all.py` | 非 Python 自测逻辑；工具链/QEMU 缺失明确失败不 skip；全量 `python3 tests/run_all.py` 绿 |
| P0-8 | 编译期 `static_assert` 全集与 `docs/antipatterns.md` + `tests/antipatterns/` 样本库及双向验证测试 | 每个违规样本命中指定 `rule_id`；编译反例非零退出且对照组零退出；坏实现被同一套单测判 fail；生产源码扫描 0 违规 |
| P0-9 | 根 `README.md` 内容更新与去 AI 味，附文风自动检查测试 | 禁用词/emoji/`——`/密集加粗检查通过，且关键技术命令与参数反向断言齐全 |

### P1（本轮后优先跟进，不阻塞本轮验收）

- 商店包/索引 Ed25519 数字签名：固件内置公钥，签名覆盖索引或包哈希，解决“gitproxy 或源同时篡改索引和包”的信任问题。
- 商店索引本地缓存与 TTL（离线可先看上次列表并标注“缓存自上次拉取”）、代理一键测速与失败自动建议备用代理、按 commit SHA 刷新绕过 CDN 缓存的快捷操作。
- 应用管理器按名称/`id` 过滤与排序、批量检查可更新项、详情页展示完整 SHA-256（可翻页查看）。
- `ActModuleApi` 扩展更多只读/宿主窄接口（如画布受限绘制回调、按键输入参数），扩展时升 `ACT_MODULE_API_VERSION` 并保持向后兼容规则，不影响已有 `abi=1` 模块（架构师另行出 ABI 增量说明）。

### P2（远期可选）

- 外置模块包装代理 Activity 的可行性预研（仅文档论证无 MMU 下的栈与生命周期边界，不承诺实现长期驻留）。
- 应用管理器内卸载后残留空目录整理、SD 卡孤儿 `.part`/`.bak` 全局扫描清理工具页。
- 商店多镜像源列表订阅（用户添加第三方仓库索引 URL，需解决跨源信任与签名问题后再做）。

## 10. 非目标（Out of Scope）

- 真机 WiFi 下载实测与真机触摸手感回归：本轮自动化验证范围为宿主 x86 单测/文件事务 harness、`qemu-xtensa` 机器码执行、源码契约与静态测试、脚本 `--check`；真机联调由人工另行验收，文档与汇报中不得把未跑的真机测试写成已验证。
- 无 MMU 下长期驻留的原生外置 Activity 进程、多任务并发执行多个 ELF、把外置 ELF 动态伪装成 `AppRegistry` 中的原生 `App*` 并直接接管 `draw`/`event`。
- 完整 Linux `dlopen`/`ld.so`：动态链接外部共享库（`DT_NEEDED`）、PLT 外部函数懒绑定、TLS、`PT_INTERP` 解释器、C++ 全局构造函数/析构函数完整运行时。
- P0 强制数字签名或安全启动信任链（P0 为 SHA-256 完整性校验，签名列 P1）。
- 改动 `.bin` `ActM` 模块头格式与 CRC32 契约，或修改 `ACT_MODULE_MAX` 影响现有 `.bin` 逻辑；改变 `IconKind` 数量/顺序；推翻重写 `files`、`music`、`online` 等无关老 Activity 的内部模式（如 `filesOpenText`、`s_editPath`、`s_pickFilter` 静态成员）——本轮只保证**新增与改动**的跨 Activity 调用全部走标准 API/Intent。
- 支持明文 `http://` 应用包或索引下载（生产代码与测试均不开 `http://` 下载后门；代理前缀和重定向同样只准 `https://`）。

## 11. 可量化验收标准

以下每条都要能用命令或测试断言客观判定（不允许“看起来正常”“基本可用”）：

1. 固件编译：`~/.platformio/penv/bin/pio run -e esp32s3`（或环境内 `pio`）返回码为 0，零编译 error。
2. 全量测试：`python3 tests/run_all.py` 返回码 0，全部组 `[PASS]`，无静默 skip；新增测试组至少包含：纯 C++ 单元测试（x86 与 QEMU 双跑）、ELF 内嵌元数据与商店集成测试、反模式双向测试、README 文风检查。
3. 既有硬约束零回退：`tests/test_intent.py` 与 `tests/test_static.py` 中原有断言一个未删、条件未放宽，全部通过（diff 检查只允许新增断言或新增禁用全局名）。`apps_remote.cpp` 仍含 `uiTabs(c, modes, 3, (int)mode)` 与 `s->panel.add(s->connectBtn)`，且 `cfg_y0 + 4*(cfg_h+cfg_gap) + cfg_h < btn_y`；`IC_COUNT == 42`。
4. 认证纯函数单测规模：SSH 认证/私钥选择矩阵 ≥12 例、ADB 配对码 ≥8 例全过；`authMethod=KEY` 私钥损坏用例断言结果严格为 `REJECT` 且非 `USE_PASSWORD`；模拟公钥被拒路径密码连接调用次数为 0；ADB 非法配对码用例网络配对/连接调用次数为 0。
5. 元数据测试规模与 sanitizer：≥30 个正/负边界用例全过；截断前缀遍历（对测试 ELF 每个字节长度截断都调一次解析器）与 ≥2000 次随机突变在 x86 下零崩溃、零越界（环境支持时开启 `-fsanitize=address,undefined` 运行返回码 0）。
6. 索引与 URL 用例：索引解析 ≥12 例、URL 拼接/防重复/路径安全 ≥15 例全过；`storeBuildUrl` 对直连和两个内置代理的前缀幂等性质断言全过；任何代理或路径注入用例拼不出非 `https://` 或含 `..` 的 URL。
7. SHA-256 对照：FIPS 向量（含百万 `'a'` 流式 `update`）与 `hashlib.sha256` 计算结果 100% 相等；截断 1B、超长 1B、翻转 1 bit 的坏包 100% 被安装状态机拒绝。
8. QEMU 真实执行闭环：交叉编译的测试 ELF 经 strip + objcopy 注入后，`.act.meta`/`.act.icon` 均为无 `A` 标志的 `PROGBITS` 节且不在 `PT_LOAD` 文件范围；在 `qemu-xtensa` 中 `elfLoad` 成功并真实执行 `act_module_entry` 返回预期值，`act_meta` 解析出的 JSON 字段与图标 200 字节与源文件完全一致。
9. 文件事务原子性：导入、同 id 更新、更新中途三类故障注入、卸载、自路径重复导入测试全过后，沙盒模块目录中 `*.part` 数量 == 0 且 `*.bak` 数量 == 0；更新失败场景旧 `<id>.elf` 的 SHA-256 与更新前完全一致。
10. 商店故障注入矩阵：第 7.4 节列出的 ≥14 类异常响应/坏索引/元数据不一致场景 100% 拒绝安装；坏索引场景下包体下载请求数为 0；已装旧包遇到坏更新时哈希保持不变；任何失败用例结束后 `.part` 和 `.bak` 残留数为 0。
11. `tools/build_store.py` 自洽与防篡改：正常构建后 `python3 tools/build_store.py --check` 退出码 0（且在没有 xtensa 工具链的 PATH 下同样可运行）；人为改动任一 `store/packages/<id>.elf` 的 1 个字节后 `--check` 退出码非 0；人为往 `index.json` 改错 `sha256` 或 `size` 后 `--check` 退出码非 0。
12. Intent 路由闭环：FakeManager 路由测试覆盖导入成功/取消/运行回传/`startActivity` 失败四种路径；生产源码契约断言确认 `appMgrApp.onIntent` 和 `onResult` 均非 `nullptr`、`appmgr` 中调用 `IR_PICK_ELF` 与 `IR_RUN_ELF` 并检查 `startActivity` 返回值、`appmgr` 源码中不调用 `elfModuleRunFile`；生产代码新增耦合全局变量扫描为 0。
13. `static_assert` 与反模式双向测试：所有 `tests/antipatterns/compile_fail/*.cpp` 编译返回码非 0 且报 `static_assert` 相关错误，`compile_pass/*.cpp` 全部编译返回码 0；`cases.json` 每条 source 样本单独过检查器都命中对应 `rule_id`；坏策略 mutant 跑同一套单测断言全部判失败；同一套源码检查器扫当前 `src/`、`include/` 返回违规数 0；`docs/antipatterns.md` 包含 AP-01 至 AP-12 全部 12 个条目及真实历史代码出处。
14. README 验收：文风自动测试通过（禁用词 0 命中、emoji 0 个、`——` 0 处、段落加粗 ≤2 对）；同时 README 中能检索到 `.act.meta`、`.act.icon`、`objcopy --add-section`、`store/index.json`、`build_store.py`、`sha256`、`gh-proxy.com`、SSH 显式认证规则与打包命令代码块。

## 12. 风险与默认假设

### 12.1 默认假设（定案执行，不作为开放问题问用户）

以下默认值若用户后续没有新指令，架构师与工程师直接按此实现，无需再向用户确认：

1. D1 商店路径与默认源：仓库根目录 `store/`，默认 `owner=fzsz-mrjiang32`、`repo=activitized-esp32`、`ref=main`；包 URL 固定拼 `<base>/store/packages/<id>.elf`，索引固定为 `<base>/store/index.json`。
2. D2 默认代理策略：出厂默认 `proxyPrefix = "https://gh-proxy.com/"`（已实测 200），内置备用 `https://ghproxy.net/`（已实测 200）；`ghfast.top` 本次实测连接失败不设内置默认。设置页可一键切「直连 GitHub」或自定义代理前缀；代理拉取失败时 UI 提示并给出切换直连入口。`gh-proxy.com` 拼接格式为 `https://gh-proxy.com/https://raw.githubusercontent.com/...`（前缀与完整原始 URL 直接相连）。
3. D3 安装位置与文件名：安装包统一放 `ACT_MODULE_DIR`（`/.act.data/modules/`），规范文件名 `<id>.elf`；本地导入也是复制进该规范路径，不建立外部文件软链/引用。管理器使用独立 `.elf` 扫描上限 `APP_PKG_MAX=32`，不改 `ACT_MODULE_MAX=16`。
4. D4 大小与超时默认：`.act.meta` ≤2048B，`.act.icon` =200B；单包下载默认上限 `STORE_MAX_PKG_BYTES = 512KB`（硬上限 1MB）；`index.json` 上限 32KB、条目 ≤64 个；超时索引 15s、包 20s、重定向最多 3 跳且全 HTTPS。
5. D5 裸 ELF 边界：裸 `.elf` 仍可从文件管理或 `elfrun` 兼容运行（经原有预检与二次确认）；管理器“导入安装”和商店安装一律要求 `.act.meta`+`.act.icon` 齐全合法；模块目录里的存量裸 `.elf` 在管理器显示为“未封装”兼容条目，可运行（跳 `elfrun`）或删除。
6. D6 UI 注册定案：`appmgr` 进 Launcher，`label="应用"`、`icon=IC_FOLDER`、`slot=20`、`launcher=true`、`external=false`；商店内嵌为 `appmgr` 子页，不注册第二个 `appstore` Activity；`elfrun` 保持 `launcher=false`。设置页原「原生模块」入口（case 14）改指 `appmgr`，`elfrun` 裸列表仍可从管理器兼容入口进入。
7. D7 Intent 枚举定案：不新增 `IntentAction`；`IntentRequest` 追加 `IR_PICK_ELF = 4`、`IR_RUN_ELF = 5`；导入文件过滤串固定为 `extra=".elf"`；`elfrun` 回传契约定为 `IntentResult.data` 非空表示已执行摘要、空表示未执行取消（`requestCode` 由 `AppManager::finish` 自动回填）。
8. D8 复用现有实现：`sha256` 直接复用纯 C++ 的 `ssh::sha256` / `ssh::Sha256`（`src/ssh_crypto.cpp`），不另引 crypto 库；JSON 解析自研纯 C++ 定长切片解析器，不加 ArduinoJson 依赖，不动 `online.cpp`/`apps_social.cpp` 的旧解析器。
9. D9 打包工具链定位：标准打包注入工具为 `xtensa-esp32s3-elf-objcopy`（顺序 `XTENSA_OBJCOPY` → `XTENSA_TOOLCHAIN_DIR` → `PATH` 中 `xtensa-esp32s3-elf-objcopy`/`xtensa-esp32-elf-objcopy`）；`tools/build_store.py --check` 与元数据解析校验为纯 Python 实现，不依赖 objcopy 存在。
10. D10 下载实现默认：索引走 `httpsGetRaw`；包体推荐 `HTTPClient` 流式写 `.part`（严格仅 HTTPS + 手动 https 重定向 + 增量 `Sha256.update`）。若架构师选 `httpsGetRaw` 内存缓冲简化版，单包默认上限自动收紧至 256KB 并仍需满足 `.part` 事务与所有校验契约。
11. D11 密码存储不变：SSH 密码明文存 NVS 的现状本轮不改成加密存储（README 如实写明风险）；`authMethod` 只管“选哪个”，不删除另一方式的已存字段（除用户显式点「清除已选私钥」或手动清空密码字段）。
12. D12 测试工具链态度：与上一轮 `test_elf_loader.py` 一致，交叉编译器或 `qemu-xtensa` 缺失属于环境失败，测试明确报错退出非 0，不允许写 `pytest.skip` 或 `return` 假通过。

### 12.2 风险与缓解

| 风险 | 触发场景 | 后果 | 缓解措施与验证 |
|---|---|---|---|
| FATFS `rename` 不覆盖已存在目标 | 同 id 更新直接 `rename(part, target)` | 更新报错或先删旧文件后新文件 rename 失败导致丢包 | 统一用 `.part` → `.bak` 备份 → rename → 删 `.bak` 三步事务 + 失败回滚；7.4 节故障注入测试验证旧包哈希不变 |
| 模块扫描槽位被 `.bin` 占满 | 模块目录 `.bin` 和 `.elf` 合计 >16 | `modulesScan()` 漏掉部分 ELF | `appmgr` 用独立 ELF 扫描 `APP_PKG_MAX=32` 并忽略 `.part`/`.bak`；测试构造 16 个 `.bin` + 多个 `.elf` 验证管理器仍列全 |
| 同步 HTTPS 下载卡界面与触摸/看门狗 | 下载放在 `draw()` 或无超时等待 | 屏幕不刷新、触摸无响应、触发异常 | 严禁在 `draw` 内联网；下载动作有明确超时与分阶段状态提示，长循环中保持 `delay(0)`/`yield()` 让出；测试断言 `appmgr` 的 `draw` 函数体不含下载调用（源码切片断言） |
| 非 NUL 终止的 ELF 节数据越界读 | 用 `strlen`/`strstr` 或字符串查找解析 `meta` | 读到相邻 ELF 字节或越界崩溃 | 纯核心一律 `(ptr, len)` 切片 + 严格 JSON tokenizer；ASan/UBSan 全前缀截断 + 2000 次突变测试 |
| objcopy 注入节导致加载器预检失败或占运行内存 | 节被标成 `SHF_ALLOC` 或链入 `PT_LOAD` | 预检拒绝或浪费内部 SRAM | 先 strip 后 `objcopy --add-section` 默认非分配节；集成测试断言无 `A` 标志、不在 `PT_LOAD` 内、`elfModuleInspectFile` 与 QEMU 执行通过 |
| gitproxy 可用性波动或返回旧缓存索引 | 代理宕机、限流 403、CDN 缓存旧 `index.json` | 拉不到商店或看到旧版本列表 | 支持一键切直连/备用前缀/自定义前缀；支持 `ref` 填 commit SHA 避开分支缓存；错误提示区分 HTTP 403/404/超时并建议换源；README 如实写明 |
| 索引与包同源导致哈希校验信任上限 | 代理或源被恶意控制同时替换 `index.json` 和 `.elf` | 哈希校验通过但包非官方版本 | PRD/README 明示 SHA-256 只保完整性与一致性、不替代签名；无 MMU 下只运行可信模块并保留安装前用户确认；Ed25519 商店签名列 P1 |
| 改动 `apps_remote.cpp` 误伤旧静态断言 | 改 tabs 参数、移动第 5 字段底边超过 `CFG_BTN_Y`、成员重名或 `kb.open` 漏 `.c_str()` | `test_static.py`/`test_unified_ui` 变红 | 把 6.6 节硬约束原样写进工程师任务清单；认证方式切换用 `uiActionList` 弹层而非加第 6 个固定字段；提交前跑全量 `run_all.py` |
| `startActivity` 栈满静默失败 | Launcher→settings→appmgr→files 等深层跳转 | 点了按钮没反应，用户以为死机 | 所有新调用检查 `startActivity` 返回值并显示提示；路由测试覆盖返回 false 分支 |

## 13. 架构师与工程师落地顺序建议（非额外需求）

1. 先做纯 C++ 核心（`auth_policy`、`act_meta`、`store_proto`）与 `static_assert`，在 x86 跑通单测矩阵与 ASan/UBSan 截断 fuzz，再接 QEMU 复跑。
2. 改 `apps_remote.cpp` 的 SSH/ADB 规则（用 `uiActionList` 保持旧布局字面量与坐标公式），立即跑旧 `test_static.py` / `test_intent.py` 验证零回退。
3. 实现 `appmgr`（注册、独立扫描、列表/详情、`onResult`、导入事务与卸载）与 `elfrun` 摘要回传小改，跑 Intent 路由与文件事务集成测试。
4. 落地 `objcopy` 打包进 `examples/elf_module` 与 `tools/build_store.py`、生成 `store/` 首批示例包（至少放 1 个合法示例包进 `store/packages/` 并生成匹配索引，避免商店首次拉取永远是空商店；示例包就是现有 hello 模块加规范元数据和合规图标，例如从仓库现有 Tabler 图标生成 200B 图标，不手绘）。
5. 接商店子页、NVS 配置与 gitproxy URL 拼接，跑假下载器 14 类故障注入。
6. 最后写 `docs/antipatterns.md`、`tests/antipatterns/` 双向测试与 README 更新及文风测试，跑全量 `tests/run_all.py` 与 `pio run` 收尾。
