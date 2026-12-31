# 外置 ELF 应用管理、应用市场与远程认证规则 — 增量架构设计

- 作者：高见远（Gao / Architect）
- 项目：`/workspace/activitized-esp32`（固件 C++17，Arduino / PlatformIO env `esp32s3`）
- 上游依据：`docs/prd-ext-app-store.md`（全文 683 行已读，含 P0-1..P0-9、D1..D12 与第 11 节 14 条量化验收）
- 本轮范围：只做架构设计与任务分解；本文落盘时不改任何业务代码、不 git commit/push。
- 图与契约约定：按单一交付文件要求，类图（`classDiagram`）与时序图（`sequenceDiagram`）全部内嵌在本文，不另建 `docs/system_design.md` 或拆散 `.mermaid` 文件。

---

## 0. 实测与源码核实结论（设计的地基，均已验证）

### 0.1 本轮亲自执行的实测命令与原始结论

在临时目录 `/tmp/arch_probe.*`、`/tmp/cxx_probe.*` 中完成（退出时自动清理，不在仓库留产物）：

1. **Xtensa 编译 strip 后 `objcopy --add-section` 默认 flags**：
   - 编译器：`/opt/xtensa-esp/bin/xtensa-esp32s3-elf-gcc`（存在完整的 `xtensa-esp32s3-elf-g++/strip/objcopy/readelf`）。
   - 命令：
     ```bash
     OBJCOPY=/opt/xtensa-esp/bin/xtensa-esp32s3-elf-objcopy
     READELF=/opt/xtensa-esp/bin/xtensa-esp32s3-elf-readelf
     "$OBJCOPY" --add-section .act.meta=meta.json --add-section .act.icon=icon.bin hello.stripped.elf def.elf
     "$READELF" -S def.elf
     "$READELF" -l def.elf
     ```
   - 实测输出关键行（`meta.json` 84B，`icon.bin` 200B=`0xc8`）：
     ```text
     [ 1] .hash         HASH       Addr 00000094 Off 000094 Size 000028 Flg A
     ...
     [13] .act.icon     PROGBITS   Addr 00000000 Off 0002b8 Size 0000c8 ES 00 Flg "" (空白)
     [14] .act.meta     PROGBITS   Addr 00000000 Off 000380 Size 000054 ES 00 Flg "" (空白)
     LOAD offset 0x000000 filesz 0x000198 memsz 0x000198 R E
     LOAD offset 0x000198 filesz 0x00008c memsz 0x00008c RW
     Section to Segment mapping:
       00  .hash .dynsym .dynstr .rela.dyn .text .rodata .got.loc
       01  .dynamic .got
       02  .dynamic
     ```
   - **结论**：
     - 本仓库工具链的 GNU objcopy `--add-section` 新建节默认就是 **`SHT_PROGBITS` 且 `Flg` 不含 `A`（无 `SHF_ALLOC`）**，`sh_addr == 0`。
     - 两节文件偏移 `0x2b8`、`0x380` 都在最后一个 `PT_LOAD` 文件尾 `0x198+0x8c = 0x224` 之后；`Section to Segment mapping` 不包含它们，`PT_LOAD` 偏移与大小与注入前完全一致。
     - objcopy 把 `.act.icon` 排在节表 `[13]`、`.act.meta` 排在 `[14]`（**不是命令行参数顺序**），解析器必须按节名查找，绝不能假定 `.act.meta` 一定在 `.act.icon` 前面。
     - 显式追加 `--set-section-flags .act.meta=contents,readonly,noload` 与 icon 同参实测也被接受，输出 `Flg` 同样为空白。**标准脚本统一显式带上这两个 `set-section-flags`，双保险防不同 binutils 默认差异**；注入后用 `readelf -S -l` 和纯 Python 节解析双重断言无 `A` 且不在任何 `PT_LOAD` 的 `[p_offset, p_offset+p_filesz)` 内。
   - 注入后文件体积：strip 后裸 ELF 为 `1824` 字节，注入两节后 `2240` 字节；两个示例商店包各约 `2.3KB`（远小于 12KB 预估，也远低于 512KB 上限）。把真实可下载 `.elf` 放进 `store/packages/` 仅增加约 5KB 仓库体积，完全合适且是用户下载商店功能的必要数据。

2. **x86 直接编译生产 `elf_loader.cpp` 与 `ssh_crypto.cpp`、ASan/UBSan 可用性**：
   - `g++ -std=c++17 -Wall -Wextra -Iinclude -Isrc -c src/elf_loader.cpp` → **rc=0，零 warning**。
   - `g++ -std=c++17 -Wall -Wextra -Isrc -c src/ssh_crypto.cpp` → **rc=0，零 warning**。
   - 用 `-std=c++17 -fsanitize=address,undefined -O1 -g` 同时链接 `src/ssh_crypto.cpp` 与 `src/elf_loader.cpp` 的小程序真实运行 → 输出 `ok e3 max=1048576`，**rc=0**（ASan 与 UBSan 在本沙箱直接可跑，默认 LSan 亦开启，测试代码必须 `delete[]` 释放堆数组）。
   - Xtensa freestanding 语法检查：`xtensa-esp32s3-elf-g++ -std=gnu++17 -nostdlib -ffreestanding -fno-exceptions -fno-rtti -fsyntax-only -Iinclude -Isrc src/elf_loader.cpp` → **rc=0**。
   - 因此**不拆 `src/sha256.*`、不改 `ssh_crypto.*`、不改 `elf_loader.cpp` 行为**：SHA-256 直接用 `ssh::Sha256` / `ssh::sha256`（`include "ssh_crypto.h"` 只有纯 C 头），ELF 预检直接链接生产 `elf_loader.cpp` 的 `actelf::elfInspect` / `actelf::elfLoad`。也不拆分额外的 `sha256` 文件，纯核心文件数更少。

3. **PlatformIO CLI 在本环境的真实位置**：
   - `pio` 不在 `PATH`，`~/.platformio/penv/bin/pio` 不存在；但 Python 包 `platformio` 已安装（Core `6.2.0`），可执行文件在 `/root/.pyenv/versions/3.11.1/bin/pio`。
   - 在仓库根目录可用 **`python3 -m platformio run -e esp32s3`** 或 `/root/.pyenv/versions/3.11.1/bin/pio run -e esp32s3`。验收测试与 README 同时给出通用 `pio run` 和本机 `python3 -m platformio run` 写法，不能写死一个不存在的 `~/.platformio/penv/bin/pio`。
   - Xtensa 交叉工具链与 QEMU 均存在：`/opt/xtensa-esp/bin`、`/usr/bin/qemu-xtensa`；`tests/elf/toolchain.py` 能自动探测。

### 0.2 源码逐行核实的关键事实（直接决定接口与拼接）

| 事项 | 源码事实（文件:行） | 对本轮设计的约束 |
|---|---|---|
| `httpsGetRaw` 响应体上限 | `httpcache.cpp:19-20,258-271`：`kMaxBodyBytes=24576`(24KB 仅缓存用)，**`kMaxFetchBytes=49152`(48KB)** 才是 `httpsGetRaw` 拉取上限 | `index.json` 上限 32KB **可以直接用 `httpsGetRaw`**（不会被 48KB 截断），且不得走 `httpGetCached`（24KB 缓存不回填）；包体默认上限 512KB **超过 48KB**，必须走 `HTTPClient` 流式写 `.part`，禁止整包塞 `String` |
| `httpsGetRaw` 重定向/TLS | `httpcache.cpp:223-274`：`setInsecure()`、`HTTPC_DISABLE_FOLLOW_REDIRECTS`、最多跟随 3 跳（`hop<4`），非 200 返回 false；`resolveLocation` 把 `//` 补 `https:`，拒绝 `http:` | 包体流式下载器沿用相同模式，但重定向策略更严：拒绝 `http://` 与 `//` 协议相对跳转，只接受绝对 `https://` 或同源 `/` 路径（解析后仍是 `https://`），最多 3 跳，总墙钟预算 20s |
| `ssh::Sha256` 位置 | `ssh_crypto.h:12-26`、`ssh_crypto.cpp:6-93`：`update/finish/sha256` 全自包含 | 流式/分块哈希直接 `ssh::Sha256::update`；安装核心对落盘 `.part` 重读分块复算 SHA-256 作为最终权威校验 |
| `uiActionList` 签名与性质 | `ui.h:64-65`：`void uiActionList(Canvas& c, const char* const* labels, int n, int sel, int16_t y0=40, int16_t rh=24)`；`ui.cpp` 中**只是画 `n` 个框和文字** | 它不处理事件！必须自己在 `RemoteState`/`AppMgrState` 保存 `menuOpen/menuSel/menuConfirm`，并在 `event` 里处理 KEY/KEY2/CONFIRM/TAP/BACK（参照 `apps_files.cpp` 的 `FM_ACTIONS` 写法） |
| `IA_PICK_FILE` 过滤与返回值 | `apps_files.cpp:25-39,98-110,~135-165,~380-420`：`extra` 赋给 `s_pickFilter`，`matchPickFilter` 小写化后按逗号拆分 `low.endsWith(ext)`；目录永远显示供进入；取消走 `mgr.finish(IntentResult(0,false))`；选中文件 `full = joinPath(s->cwd, en.name)`，初值 `cwd = SD_ROOT = "/"` | `extra=".elf"` 精确筛 `.elf` 无需改 `apps_files.cpp` 过滤逻辑；`r.data` 是**以 `/` 开头的应用层路径**（如 `/pkgs/a.elf`、`/.act.data/modules/a.elf`），**不带 `/sdcard`**（`apps_remote.cpp:801` 的 `String(SD_MOUNT)+r.data` 可证） |
| `/sdcard` 前缀与 `sdRename` | `config.h`：`SD_MOUNT="/sdcard"`、`ACT_FS_ROOT="/sdcard/.act.data"`；`store.cpp:147-152`：`sdRename` 只在输入不以 `SD_MOUNT` 开头时补 `/sdcard` 再调 POSIX `rename` | 纯核心统一使用应用层路径（`/.act.data/modules/...`）；`PkgFs` 固件适配层**一次且仅一次**把路径规范化为 POSIX `/sdcard/...`（已带 `/sdcard/` 边界前缀则不重复加），避免 `/sdcard/sdcard/...` |
| `module.cpp` 扫描路径与上限 | `module.cpp:9,71-122`：`String dir = String(ACT_FS_ROOT)+"/modules"` 用 `opendir/readdir` POSIX；`.bin` 与 `.elf` 共享 `s_mods[16]`；`.elf` 分支调 `elfModuleInspectFile`（只读） | `ACT_MODULE_MAX=16` 与 `modulesScan` 不改逻辑；新增独立 `appPkgsScan` 用 POSIX `String(ACT_FS_ROOT)+"/modules"` 扫全部 `.elf`（≤`APP_PKG_MAX=32`），跳过 `.part`/`.bak`/点开头的文件 |
| `elfModuleInspectFile` / `elfModuleRunFile` | `module_elf.cpp:188-220,222-324`：应用路径经 `normalizeSdAppPath` 转 `SD_MMC.open`；`elfModuleInspectFile` malloc 文件缓冲后调 `actelf::elfInspect` 并 free，不分配执行内存；`elfModuleRunFile` 分配 `MALLOC_CAP_INTERNAL\|MALLOC_CAP_EXEC`，调完即 `elfUnload` | 预检与运行封装保留；`appmgr` 只调 `elfModuleInspectFile` 与 `appPkgReadEmbedded`，绝不直接调 `elfModuleRunFile`；`.elf` 加载只映射 `PT_LOAD`（`elf_loader.cpp` 只处理 `p_type==PT_LOAD`），非 ALLOC 自定义节不进 RAM |
| `elf_runner.cpp` 现状 | `elf_runner.cpp:61-73,197-261`：`onIntent` 带 `.elf` 路径进 `ELP_DETAIL` 且 `from_list=false`；详情 BACK 且 `!from_list` 返回 false → `AppManager::dispatch` 自动 `finish(IntentResult())`；结果页 BACK/TAP/CONFIRM 已调 `mgr.finish(IntentResult(0, summary.ok, summary.message))`；`elfRunnerApp` 第 10 项 `onIntent` 非空、第 11 项 `onResult` 为 `nullptr` | 只需抽 `finishExecuted` 保证执行后 `message` 为空时也回传非空摘要兜底串，并可把 `Intent.extra` 作为模块 `arg` 透传；未执行取消天然回传 `data=""`；`elfRunnerApp.onResult` 保持 `nullptr` 符合 PRD，**`appMgrApp.onResult` 必须非空** |
| `AppManager` 栈与 `finish` | `manager.cpp:24-63`：`startActivity` 在 `_n>=6` 或目标不存在时返回 `false`；`finish` 用栈顶保存的 `requestCode` **覆盖**结果里的 `requestCode` 再回调父 Activity `onResult`；BACK 未被消费则 `finish(IntentResult())` | `appmgr` 所有 `startActivity` 必须检查布尔返回并写 `notice`；`onResult` 用 `r.requestCode` 分派，不依赖被调方传 `requestCode` |
| 设置项 case 14 | `apps_net.cpp` `kSetCount=15`，`kSetItems[14]` 确为 `"原生模块"`（0..14），`case 14` 现在启动 `Intent(IA_OPEN, "elfrun")` | 把 `kSetItems[14]` 改为 `"应用管理"`、`case 14` 改启动 `"appmgr"`；其他索引（含 13 `"SD 卡升级固件"`）一律不动；`appmgr` 内保留「全部ELF」按钮进 `elfrun` 列表 |
| 注册表与图标常量 | `registry.cpp` 现有 26 项，`launcher=true` 为 slot 0..19 共 20 个；`AppRegistry::kMax=32`；`apps_launcher.cpp` 动态 3×3 分页，`PER_PAGE=9`；`ui.h` `IC_COUNT==42` 锁死；`icons.h` `ICON_PX=40, ICON_STRIDE=5, ICON_BYTES=200` | `appmgr` 用 `{"appmgr", "应用", &appMgrApp, IC_FOLDER, 20, true, false}`；注册总数 27、Launcher 图标 21 个 → **3 页（9/9/3）**；不新增任何 `IC_*`；`ACT_MODULE_API_VERSION` 在 `include/act_module_api.h:10` 为 `1u` |
| `.gitignore` | 仓库 `.gitignore` 含 `*.bin` 与 `.pio/`，**不含** `*.elf` 或 `store/` | `store/packages/*.elf` 正常入库；图标源不能放未跟踪的 `.bin` 文件，改用 **400 字符 hex 文本 `icon.hex`**（可 diff、不被 ignore），由脚本转成临时 `icon.bin` 喂给 objcopy |
| 纯核心在 QEMU 的运行方式 | `tests/test_elf_loader.py:555-571` 与 `tests/elf/xtensa_runtime.S`：freestanding `-nostdlib -fno-builtin -static`，自带 `memcpy/memset/memmove/memcmp/strlen` 与 `_start`/`act_sys_write`/`act_sys_exit`，链接后断言 `nm -u` 为空且反汇编无 `muluh` | 新纯逻辑模块只含 `<stdint.h>/<stddef.h>/<string.h>` 与 `ssh_crypto.h`，不用 `std::string/std::vector/new`，避免 64 位非 2 幂除法；QEMU 复跑测试复用 `xtensa_runtime.S` + 自带 freestanding 内存函数与 `harness_main`，并断言 `nm -u` 为空、无 `muluh` |

补充安全事实：`ssh_crypto` 的 `Sha256` 只依赖 `<string.h>`；`icons.h` 也只含 `<stdint.h>`，因此 `act_meta.h` 可直接包含 `icons.h` 与 `act_module_api.h` 做编译期常量关联而不引入 Arduino。

---

# Part A: System Design

## 1. Implementation Approach

### 1.1 核心技术难点与选型

| 难点 | 风险 | 选型与理由 |
|---|---|---|
| SSH 双凭据并存与私钥损坏静默降级 | 用户不知用哪个身份；密码被发往非预期服务器 | **纯函数策略 + 显式 NVS `authMethod`**（`src/auth_policy.*`）。UI 只收集输入和按 `AuthDecision` 执行，决策/迁移/私钥选择状态迁移/清除全部可单测；用 `uiActionList` 弹层不增加第 6 个配置字段，保住布局硬约束 |
| ADB 可空配对码“少一位当直连” | 格式错被当成未配对，报底层 TCP 错 | `adbPairDecide` 纯函数二分：trim 后空=`DIRECT`，恰好 6 个 ASCII 数字=`RUN`，其余=`INVALID`；键盘最大输入长度放宽到 16 以便用户看见并改正多位/错位输入，不再静默赋空 |
| 非 NUL 结尾 ELF 节 JSON 严格解析 | `strlen/strstr` 越界读、重复键/编码差异、脏字符串展示 | 自研纯 C++ **切片 JSON tokenizer/parser**（`src/act_meta.cpp`）：显式 `(ptr,len)` + `readAt` 回调双入口、UTF-8 严格校验与代理对、重复键拒绝、深度与键数上限、先解析到局部临时结构全部通过再拷贝到输出 |
| 非 `SHF_ALLOC` 元数据定位与 ELF 预检隔离 | 元数据混入 `PT_LOAD`、重复节二义性、畸形节表溢出 | `objcopy` 事后注入（绕开 `--gc-sections`）；`act_meta` 按节名去重计数、校验 `SHT_PROGBITS`、`!SHF_ALLOC`、`sh_addr==0`、尺寸与文件边界，并核对不与任何 `PT_LOAD` 文件区间重叠；运行预检完全交给未改动的 `actelf::elfInspect` |
| FATFS `rename` 不覆盖目标与掉电/失败残留 | 先删旧再 rename 失败丢旧包；`.part/.bak` 污染扫描 | 同目录 `.elf.part` → `.elf.bak` 备份 → rename 提交 → 失败回滚 → 成功后删 `.bak`；纯核心通过 `PkgFs` C 函数表操作 VFS，x86 测试注入真实 POSIX 临时目录，固件适配到 `/sdcard` POSIX；扫描只认 `.elf` 后缀，启动另做受控孤儿恢复 |
| 商店下载可测性与 HTTPS/重定向上限 | 单测不能依赖外网；大包装进 `String` 失败 | 纯核心依赖可注入 `StoreDownloader` 接口 + `PkgFs` + `StoreInspectHooks`；固件包下载用堆分配 `WiFiClientSecure+HTTPClient` 流式写 sink（`.part`），手动最多 3 跳且全 HTTPS；索引走 `httpsGetRaw`（48KB 上限覆盖 32KB 索引） |
| 跨 Activity 合规与无外置 `App*` 伪造 | 全局变量耦合、绕过二次确认、栈满无反馈 | 只注册宿主 `appmgr`，商店内嵌为子标签；运行经 `Intent(IA_OPEN,"elfrun",path)` + `IR_RUN_ELF` 二次确认，导入经 `Intent(IA_PICK_FILE,"files",String(),".elf")` + `IR_PICK_ELF`；所有 `startActivity` 检查返回值，`onResult` 非空 |
| 防回潮与真单测 | 只写文档没人看；测试在 Python 重写规则自嗨 | 生产纯 C++ 直接编译到 x86（ASan/UBSan）与 freestanding Xtensa QEMU 双跑；`static_assert` 正反编译样本；确定性 `rule_id` 源码扫描 + 坏策略 mutant 同断言判 fail；接入 `run_all.py` 固定 **11 组** |

### 1.2 分层架构

```text
┌──────────────────────── Arduino / ESP32 适配与 Activity 层 ────────────────────────┐
│ apps_appmgr.cpp (appmgr UI/onIntent/onResult/状态)   apps_remote.cpp (SSH/ADB UI)    │
│ elf_runner.cpp (确认运行与摘要回传)  apps_net.cpp (设置 case 14 -> appmgr)           │
│ store_net.cpp (HTTPClient 流式 HTTPS 下载、httpsGetRaw 索引、SD POSIX PkgFs 适配)     │
│ module_elf.cpp (SD File/POSIX readAt 元数据薄包装、appPkgsScan、原有预检/运行封装)    │
└───────────────┬────────────────────────────────────────────────────────────────────┘
                │ 仅通过 C 结构 / 定长数组 / 函数指针表 / const char* 调用
┌───────────────▼──────────── 纯 C++17 核心（零 Arduino、零 String/SD_MMC） ──────────┐
│ auth_policy.cpp  sshAuthDecide / adbPairDecide / sshKeyPickApply / 迁移与清除        │
│ act_meta.cpp     actMetaParse / actMetaParseReader + 严格切片 JSON/UTF-8 解析器      │
│ store_proto.cpp  index.json 解析 / URL 拼接 / SHA-256 校验 / PkgFs 安装事务与回滚     │
└───────────────┬────────────────────────────────────────────────────────────────────┘
                │ 复用已验证的纯 C++ 生产实现（本轮不改其行为）
        ssh_crypto.cpp (ssh::Sha256)      elf_loader.cpp (actelf::elfInspect 等)
```

设计模式：纯核心采用**策略模式（Strategy）+ 依赖注入（接口表/回调表）**；固件 Activity 沿用仓库既有**轻量生命周期回调 + 实例状态块**（`App.create/destroy/draw/event/onIntent/onResult`）。不把每个 ELF 包装成原生 `App*`（无 MMU、一次性调用后立即卸载，无法支撑跨帧 `draw/event`）。

---

## 2. File List

新增 `src/` 业务文件共 **9 个**（4 对 `.h/.cpp` + `apps_appmgr.cpp` = 8+1=9，满足 ≤10 业务源文件目标）；测试专用 main 一律放 `tests/native/`，**绝不放进 `src/`**（PlatformIO 会编译 `src/` 下所有 `.cpp`）。

### 2.1 生产、配置、脚本与仓库商店文件清单

| 相对路径 | 状态 | 归属任务 | 职责与改动边界 |
|---|---|---|---|
| `platformio.ini` | 修改 | T1 | 注释说明可选 `STORE_GH_OWNER/STORE_GH_REPO/STORE_GH_REF` 覆盖宏；保留 `-std=gnu++17` 与 `adafruit/Adafruit GFX Library@^1.11.11`，不新增库依赖 |
| `src/intent.h` | 修改 | T1 | `IntentRequest` 末尾追加 `IR_PICK_ELF=4`、`IR_RUN_ELF=5`；锁旧值与唯一性的 `static_assert`；`IntentAction` 不动 |
| `src/elf_format.h` | 修改 | T1 | 增加 `SHT_PROGBITS=1`、`SHT_STRTAB=3`、`SHF_ALLOC=0x2` 常量与断言（保持 `ShdrDisk==40`） |
| `src/apps.h` | 修改 | T1 | 增加 `extern const App appMgrApp;`（满足注册表解耦测试） |
| `src/registry.cpp` | 修改 | T1 | 注册 `{"appmgr", "应用", &appMgrApp, IC_FOLDER, 20, true, false}`；原有注册项顺序不变 |
| `src/auth_policy.h` / `.cpp` | 新增 | T2 | 纯认证/ADB 决策、NVS 迁移、私钥选择/清除纯状态函数、错误文案 |
| `src/act_meta.h` / `.cpp` | 新增 | T2 | 常量与定长结构、严格 JSON/UTF-8 解析、ELF 节定位（切片与 `readAt` 双入口）、分级状态码 |
| `src/store_proto.h` / `.cpp` | 新增 | T2 | 商店索引解析、URL/路径构造函数、SHA hex 校验、`PkgFs`/`StoreDownloader`/`StoreInspectHooks` 接口与安装/导入/提交/卸载/恢复事务核心 |
| `src/module_elf.h` / `.cpp` | 修改 | T2 | 保留原 `elfModuleInspectFile`/`elfModuleRunFile` 签名；新增 `AppPkgEntry`、`appPkgsScan`、`appPkgReadEmbedded`、`appPkgListOrphanRecover` |
| `src/apps_remote.cpp` | 修改 | T2 | `authMethod` NVS 与迁移、认证 `uiActionList` 弹层、`rmSyncLabels`、`rmOnResult` 安全换钥、`rmStart`/`PH_CONNECTING` 显式分支、ADB 配对校验 |
| `tools/build_store.py` | 新增 | T3 | `--inject` / 默认编译打包或 `--pkgs` 生成索引 / 纯 Python `--check`；严格拒绝重复节、坏 flags、哈希/尺寸/元数据不一致 |
| `examples/elf_module/build.sh` | 修改 | T3 | 编译 → strip → 读取 `meta.json` 与 `icon.hex`（转临时 `.bin`）→ objcopy 注入（显式 set-section-flags）→ 验证；`--bare` 可选只产裸 ELF |
| `examples/elf_module/meta.json` / `icon.hex` | 新增 | T3 | 示例模块规范元数据与 200B 图标 hex 源（由现有 Tabler 图标生成） |
| `examples/elf_module/README.md` | 修改 | T3 | 更新为 strip + objcopy 标准命令与裸 ELF 兼容说明 |
| `store_src/hello_demo/module.c`、`meta.json`、`icon.hex` | 新增 | T3 | 商店示例包 1 的可复现源与元数据（基于 hello 示例，使用 `host_mix`/`log_write`/`arg_view`） |
| `store_src/mix_echo/module.c`、`meta.json`、`icon.hex` | 新增 | T3 | 商店示例包 2（返回 `host_mix` 与参数长度组合值并写日志，便于验证不同包） |
| `store/packages/hello_demo.elf`、`store/packages/mix_echo.elf` | 新增（生成入库） | T3 | 已 strip + 注入 `.act.meta`/`.act.icon` 的真实可下载 ELF（各约 2.3KB） |
| `store/index.json` | 新增（生成入库） | T3 | 机器生成、按 `id` 升序的索引，含真实 `size` 与小写 `sha256` |
| `src/store_net.h` / `.cpp` | 新增 | T4 | 固件 HTTPS 包流式下载器（堆会话、3 跳全 HTTPS、20s 总预算）、索引 `httpsGetRaw` 拉取、SD POSIX `PkgFs` 与 `StoreInspectHooks` 适配 |
| `src/apps_appmgr.cpp` | 新增 | T4 | `appMgrApp` 全部生命周期与 `onIntent/onResult`；已安装/市场标签、详情图标、导入/卸载/更新确认、代理源 NVS 设置、调用纯事务核心 |
| `src/elf_runner.cpp` | 修改 | T4 | 抽 `finishExecuted` 确保已执行回传 `data` 恒非空摘要；`extra` 非空时作为 `arg` 传入 `elfModuleRunFile`；保留 BACK 默认契约 |
| `src/apps_net.cpp` | 修改 | T4 | `kSetItems[14]` 改 `"应用管理"`，`case 14` 启动 `Intent(IA_OPEN, "appmgr")` 并检查返回值 |
| `README.md` | 修改 | T5 | 修正过时数字/笔误，补打包、商店/gitproxy、管理器、SSH/ADB 规则与信任边界；全篇去 AI 味过文风测试 |

明确**不改**的文件：`src/elf_loader.cpp/.h`（除 `elf_format.h` 增常量外）、`src/ssh_crypto.cpp/.h`、`src/ssh_key.*`、`include/act_module_api.h`（ABI 仍 `1u`）、`src/ui.h`（`IC_COUNT=42` 不动，`uiActionList` 已够用）、`src/module.h`（`ACT_MODULE_MAX=16` 与 `ACT_MODULE_DIR` 不动）、`src/apps_files.cpp` 核心过滤与回传逻辑、`src/manager.cpp`。

### 2.2 文档与测试文件清单（严格按文件归属，杜绝两个任务写同一文件）

| 相对路径 | 状态 | 归属任务 | 职责 |
|---|---|---|---|
| `tests/native/core_unit_main.cpp` | 新增 | T2 | 纯 C++ 单测主程序（x86 `main` 与 Xtensa `harness_main` 双入口；含内存 VFS、Fuzz、`--mutant` 自证模式） |
| `tests/test_ext_unit.py` | 新增 | T2 | x86 ASan/UBSan 编译运行与 `--mutant` 检查；Xtensa freestanding 交叉编译并在 `qemu-xtensa` 复跑 |
| `tests/test_store_build.py` | 新增 | T3 | 打包、`--check`（无 objcopy PATH）、篡改 1B/sha/size/孤儿/重复检测、strip 后保留验证 |
| `tests/test_appmgr_intent.py` | 新增 | T4 | 带栈深 6 限制的 `FakeManager` 模型路由 + `appmgr` 生产源码契约断言 |
| `tests/test_intent.py` | 仅追加修改 | T4 | 原函数一字不删，只在 `test_no_global_coupling` 禁用元组追加新全局名（如 `"g_appMgr"` 等） |
| `tests/native/qemu_meta_elf_main.cpp` | 新增 | T5 | freestanding QEMU 测试体：对嵌入的最终 ELF 字节做 `elfLoad/elfCallEntry/elfUnload` + `act_metaParse` |
| `tests/native/posix_vfs_main.cpp` | 新增 | T5 | x86 真实 `mkdtemp` 临时目录 `PkgFs`、可编程假下载器与故障注入 CLI（调生产事务核心） |
| `tests/test_ext_integration.py` | 新增 | T5 | 交叉编译+注入+QEMU 执行/解析闭环、POSIX 文件事务闭环、≥20 种商店故障矩阵 |
| `docs/antipatterns.md` | 新增 | T5 | AP-01..AP-14 五段式中文文档（含历史真实代码文件/行号与拦截方式） |
| `tests/compliance.py` | 新增 | T5 | 纯标准库双视图（代码视图/字符串视图）词法处理与规则表 `scan_source_text` |
| `tests/antipatterns/cases.json` | 新增 | T5 | 机器可读清单：source / behavior / compile_fail / compile_pass 条目与期望 |
| `tests/antipatterns/source/*.snippet` | 新增（14 个独立文件） | T5 | 14 类典型违规源码片段，扩展名非 `.cpp` 不被任何构建误编译 |
| `tests/antipatterns/compile_fail/*.cpp`（6 个）、`compile_pass/*.cpp`（6 个） | 新增 | T5 | 故意触发断言的翻译单元与同名配对的正对照组 |
| `tests/test_antipatterns.py` | 新增 | T5 | 双向拦截：样本精确命中、生产 0 违规、编译正反例、mutant 被同套断言判 fail |
| `tests/test_readme_style.py` | 新增 | T5 | README 禁用词/emoji/`——`/段落加粗检查与关键技术命令反向断言 |
| `tests/run_all.py` | 修改 | T5 | 原 9 组函数全保留，新增 2 个组合计 **11 组**（组合方式见 8.4） |

---

## 3. Data Structures and Interfaces

### 3.1 全局常量、路径与定长布局约定

1. **路径两分**（纯核心永远只见应用层路径，适配层负责转换）：
   - 应用层路径：以 `/` 开头、不带挂载点，如 `/.act.data/modules/<id>.elf`。`ACT_MODULE_DIR` = `"/.act.data/modules/"`（含尾斜杠）。
   - POSIX 路径：`/sdcard/.act.data/modules/...`，仅供 `opendir/stat/open/rename/unlink` 使用。
   - 固件统一转换纯辅助函数 `toPosixSdPath`（放 `store_net.cpp`/`module_elf.cpp` 共用的内部小函数）：若路径已等于 `"/sdcard"` 或以 `"/sdcard/"` 开头则原样返回；否则若首字符是 `'/'` 则返回 `String(SD_MOUNT) + p`；其他相对路径直接判非法返回空串。**严禁裸写 `String(SD_MOUNT)+path` 而不做前缀判断**（`apps_remote.cpp:801` 旧代码路径来自 files 根相对所以碰巧安全，新代码统一走安全辅助）。
2. **定宽与端序**：ELF 字段读取全部 `rd16le/rd32le` 或 `memcpy` 到小端临时整型后转换；**任何位置禁止 `*(const uint32_t*)(p+off)` 强转解引用**（Xtensa 非对齐访问会异常，x86 也会触发 UBSan）。所有区间检查先验 `off <= size`，再用 `len <= size - off` 判断；乘法先验 `count <= (size - off) / entsize`，需要 64 位中间值时用 `uint64_t` 且**不做 64 位除法**（QEMU `muluh`/软除兼容考虑）。
3. **字符集与 NUL**：所有纯 C 接口接收的输入字符串按 NUL 结尾处理（外部入口），解析器内部切片绝不依赖 NUL；输出到定长 `char` 数组统一显式写 `'\0'`。`description` 中的 `\n` 只在 JSON 解码层合法，UI 单行显示前替换为空格再 `txtEllipsize`。

### 3.2 `src/auth_policy.h/.cpp` — 显式认证与配对决策（纯核心）

接口定案（纯函数 + POD，不含 Arduino）：

```cpp
#pragma once
#include <stdint.h>
#include <stddef.h>

enum SshAuthMethod : uint8_t { SSH_AUTH_PASS = 0, SSH_AUTH_KEY = 1 };
enum AuthAction : uint8_t { USE_PASSWORD = 0, USE_KEY = 1, REJECT = 2 };  // 已全仓 grep 无同名符号
enum AuthErr : uint8_t {
  AUTH_ERR_OK = 0,
  AUTH_ERR_EMPTY_PASSWORD = 1,
  AUTH_ERR_KEY_PATH_EMPTY = 2,
  AUTH_ERR_KEY_NOT_LOADED = 3,
  AUTH_ERR_METHOD_INVALID = 4,
  AUTH_ERR_COUNT = 5
};

struct AuthInput {
  uint8_t authMethod;   // 0=PASS, 1=KEY（来自 NVS/RemoteState，不存进 keyPath 推导）
  bool hasPassword;     // pass.length() > 0
  bool hasKeyPath;      // keyPath.length() > 0
  bool keyLoaded;       // 本次已成功加载且 key.type != NONE、alg/pubBlob 就绪
};
struct AuthDecision { uint8_t action; uint8_t errCode; }; // 分别取 AuthAction / AuthErr

AuthDecision sshAuthDecide(const AuthInput& in);
const char* authErrText(uint8_t errCode);  // "密码为空" / "私钥未加载或格式不支持" 等纯静态串
constexpr bool sshAuthMayFallbackToPassword() { return false; } // 公钥被拒也绝不回退密码

// ADB 配对：对输入去首尾 ASCII 空白(' ','\t','\r','\n')后判定；内部空白/非数字均 INVALID
enum AdbPairAction : uint8_t { ADB_PAIR_DIRECT = 0, ADB_PAIR_RUN = 1, ADB_PAIR_INVALID = 2 };
uint8_t adbPairDecide(const char* code);          // nullptr 视为空 -> DIRECT（调用方正常传非空）
bool adbPairExtractCode(const char* code, char out6[7]); // 仅 RUN 时写 6 位数字+NUL

enum SshKeyPickStatus : uint8_t {
  SSH_PICK_APPLIED = 0,             // 新私钥已验证可加载：换路径、keyLoaded=true、method=KEY
  SSH_PICK_UNCHANGED_CANCEL = 1,    // 用户取消或空路径：状态完全不动
  SSH_PICK_KEEP_OLD_BAD_KEY = 2     // 新文件加载/公钥提取失败：保留原路径与原 method
};
struct SshAuthKeyState {           // 纯逻辑影子状态；UI 同步到 String keyPath 与 SshKey
  uint8_t authMethod;
  bool keyLoaded;
  char keyPath[128];               // 应用层私钥路径 <=127B（模块/常规密钥路径充足）
};
SshKeyPickStatus sshKeyPickApply(SshAuthKeyState& st, bool ok,
                                 const char* pickedPath, bool newKeyLoaded);
void sshAuthClearKey(SshAuthKeyState& st);        // 清 keyPath/keyLoaded=false，authMethod=PASS
uint8_t sshAuthMigrateMethod(uint8_t nvsRaw, bool hasKeyPath);
// nvsRaw<=1 原样返回（合法已存值）；nvsRaw>1（默认 0xFF 表示无键）时：hasKeyPath?KEY:PASS
```

决策矩阵（`sshAuthDecide` 唯一实现，UI 不得复制 if 链）：

| `authMethod` | `hasPassword` | `hasKeyPath` | `keyLoaded` | 结果 `action` | `errCode` / 文案 |
|---|---|---|---|---|---|
| `PASS`(0) | true | 任意（false/true） | 任意（false/true） | `USE_PASSWORD` | `AUTH_ERR_OK`（即使私钥已加载也走密码） |
| `PASS`(0) | false | 任意 | 任意 | `REJECT` | `AUTH_ERR_EMPTY_PASSWORD` → `"密码为空"` |
| `KEY`(1) | 任意 | true | true | `USE_KEY` | `AUTH_ERR_OK`（即使密码非空也走私钥） |
| `KEY`(1) | 任意 | false | 任意 | `REJECT` | `AUTH_ERR_KEY_PATH_EMPTY` → `"私钥未加载或格式不支持"`（UI 可附加“未选择私钥路径”提示，但归一错误码明确） |
| `KEY`(1) | 任意 | true | false | `REJECT` | `AUTH_ERR_KEY_NOT_LOADED` → `"私钥未加载或格式不支持"` |
| 其它（2..255） | 任意 | 任意 | 任意 | `REJECT` | `AUTH_ERR_METHOD_INVALID`（防御 NVS 损坏，绝不默认落密码） |

### 3.3 `src/act_meta.h/.cpp` — ELF 内嵌元数据/图标严格解析

#### 常量与数据结构

```cpp
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "icons.h"              // 纯 <stdint.h>：ICON_PX=40, ICON_STRIDE=5, ICON_BYTES=200
#include "act_module_api.h"     // 纯 C：ACT_MODULE_API_VERSION = 1u

#ifndef ACT_META_MAX_BYTES
#define ACT_META_MAX_BYTES 2048
#endif
#ifndef ACT_ICON_BYTES
#define ACT_ICON_BYTES ICON_BYTES
#endif
#define ACT_META_FORMAT_VERSION 1u
#define ACT_ID_MAX 32
#define ACT_NAME_MAX 64
#define ACT_VERSION_MAX 32
#define ACT_AUTHOR_MAX 64
#define ACT_DESC_MAX 256
#define ACT_SHNUM_MAX 512
#define ACT_JSON_MAX_DEPTH 16
#define ACT_JSON_MAX_ACTIVE_KEYS 128

#define ACT_META_FLAG_HAS_META 0x1u
#define ACT_META_FLAG_HAS_ICON 0x2u

struct ActPkgMeta {              // 纯 char 数组，无填充歧义：sizeof == 453
  char id[33];                   // 1..32 字符规则 ^[a-z0-9_]{2,32}$ + NUL
  char name[65];                 // UTF-8 1..64B + NUL
  char version[33];              // 1..32B [A-Za-z0-9.+-] + NUL（PRD 3.3 上限 32，故为 33 而非 25）
  char author[65];               // 可选，0..64B UTF-8 无控制字符 + NUL
  char description[257];         // 可选，0..256B 允许 \n 无其他控制字符 + NUL
};
```

布局锁定（标准 C++17，指针成员解引用只在 `sizeof` 不求值操作数中）：

```cpp
static_assert(sizeof(ActPkgMeta) == 453, "ActPkgMeta byte layout");
static_assert(sizeof(((ActPkgMeta*)nullptr)->id) == 33, "id buffer 33");
static_assert(sizeof(((ActPkgMeta*)nullptr)->name) == 65, "name buffer 65");
static_assert(sizeof(((ActPkgMeta*)nullptr)->version) == 33, "version buffer 33");
static_assert(sizeof(((ActPkgMeta*)nullptr)->author) == 65, "author buffer 65");
static_assert(sizeof(((ActPkgMeta*)nullptr)->description) == 257, "description buffer 257");
static_assert(ICON_BYTES == 200 && ICON_PX == 40 && ICON_STRIDE == 5, "icon bytes must be 200");
static_assert(ACT_ICON_BYTES == ICON_BYTES, "icon bytes must be 200");
static_assert(ACT_META_MAX_BYTES >= 128 && ACT_META_MAX_BYTES <= 8192, "meta max bytes range");
static_assert(ACT_MODULE_API_VERSION >= 1u, "module api version");
static_assert(ACT_META_FORMAT_VERSION == 1u, "meta format version");
```

状态码与错误码（0 为成功，正数递增，独立枚举不与 `actelf::ElfError` 混值）：

```cpp
enum ActMetaStatus : uint8_t {
  ACT_META_OK = 0,          // meta+icon 都存在且完全合法
  ACT_META_NO_EMBED = 1,    // 两节都不存在（裸 ELF）
  ACT_META_META_ONLY = 2,   // meta 存在且合法，icon 节缺失；outMeta 有效、iconOut 全 0
  ACT_META_ICON_ONLY = 3,   // icon 存在且合法 200B，meta 节缺失；iconOut 有效、outMeta 全 0
  ACT_META_INVALID = 4,     // 任何重复节/flags/尺寸/JSON/UTF-8/ABI/entry/配对损坏；两个输出全 0
  ACT_META_STATUS_COUNT = 5
};

enum ActMetaErr : uint16_t {
  ACT_META_ERR_OK = 0,
  ACT_META_ERR_ARG, ACT_META_ERR_ELF_HDR, ACT_META_ERR_MACHINE,
  ACT_META_ERR_SECTION_BOUNDS, ACT_META_ERR_SHSTR, ACT_META_ERR_PHDR_BOUNDS,
  ACT_META_ERR_DUP_SECTION, ACT_META_ERR_SECTION_TYPE, ACT_META_ERR_SECTION_ALLOC,
  ACT_META_ERR_SECTION_ADDR, ACT_META_ERR_SECTION_IN_LOAD, ACT_META_ERR_SECTION_SIZE,
  ACT_META_ERR_BOM, ACT_META_ERR_NUL, ACT_META_ERR_UTF8, ACT_META_ERR_JSON_SYNTAX,
  ACT_META_ERR_JSON_DEPTH, ACT_META_ERR_JSON_DUP_KEY, ACT_META_ERR_JSON_TRAILING,
  ACT_META_ERR_FIELD_MISSING, ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_FORMAT_VERSION,
  ACT_META_ERR_ID, ACT_META_ERR_NAME, ACT_META_ERR_VERSION, ACT_META_ERR_AUTHOR,
  ACT_META_ERR_DESCRIPTION, ACT_META_ERR_ENTRY, ACT_META_ERR_ABI, ACT_META_ERR_ICON_FIELD,
  ACT_META_ERR_COUNT
};

struct ActByteReader {
  void* ctx;
  uint32_t size;                                  // 文件总字节数
  bool (*readAt)(void* ctx, uint32_t off, uint8_t* dst, uint32_t len); // 必须恰好读 len 字节
};

ActMetaStatus actMetaParseReader(const ActByteReader& r,
                                 ActPkgMeta& outMeta, uint8_t iconOut[ACT_ICON_BYTES],
                                 uint32_t& flagsOut, ActMetaErr& err);
ActMetaStatus actMetaParse(const uint8_t* buf, size_t len,
                           ActPkgMeta& outMeta, uint8_t iconOut[ACT_ICON_BYTES],
                           uint32_t& flagsOut, ActMetaErr& err);
bool actMetaIdValid(const char* id);              // ^[a-z0-9_]{2,32}$
bool actMetaVersionValid(const char* version);    // 1..32B，字符集 [A-Za-z0-9.+-]
const char* actMetaErrText(ActMetaErr e);         // 静态中文错误短语
```

行为保证（单测逐条断言）：
- 函数入口立即把 `outMeta`、`iconOut` 清零并置 `flagsOut=0`、`err=ACT_META_ERR_OK`；JSON 先解析进栈上局部 `ActPkgMeta tmp{}`（仅 453B），全部字段校验通过后一次性 `memcpy` 到 `outMeta`。**失败路径绝不残留半个解析成功的字符串**。
- `ACT_META_NO_EMBED` / `META_ONLY` / `ICON_ONLY` 时 `err` 为 `ACT_META_ERR_OK`；缺一节本身在列表层是“未封装/元数据不全”，只有“两节都有但内容坏”或“某节存在但其自身非法（含单独 meta 非法/单独 icon 长度错）”或“同名节重复”才返回 `ACT_META_INVALID` 和非零 `err`。

#### ELF 节定位算法（`actMetaParseReader` 与 `actMetaParse` 共用同一套代码）

1. `size >= 52`，读前 52B：magic `7F 'E' 'L' 'F'`、`e_ident[4]==ELFCLASS32(1)`、`e_ident[5]==ELFDATA2LSB(1)`、`e_version`(offset 20)==1、`e_machine`(offset 18，用 `rd16le`)==`EM_XTENSA(94)`。`ET_DYN` 留给 `elfInspect` 判定，元数据函数不重复判 `e_type`（裸工具链构造测试节表更直接）。
2. 读 `e_phoff`(28, u32)、`e_shoff`(32, u32)、`e_phentsize`(42, u16)、`e_phnum`(44, u16)、`e_shentsize`(46, u16)、`e_shnum`(48, u16)、`e_shstrndx`(50, u16)：
   - `shnum > 0 && shnum <= 512 && shentsize == 40`、`shstrndx < shnum`；`shoff <= size && shnum <= (size - shoff)/40`。
   - 若 `phnum > 0`：校验 `phentsize == 32 && phnum <= 64 && phoff <= size && phnum <= (size - phoff)/32`；用 `phdr` 收集最多 64 个 `PT_LOAD` 的 `(p_offset, p_filesz)` 区间（放栈上 `uint32_t loadOff[64], loadSz[64]` 共 512B），`p_filesz` 超文件界的段跳过（`elfInspect` 会拒绝坏段，元数据函数只用于重叠比对）。
3. 读 `shstrndx` 的 `Shdr`（用 `readAt` 读 40B 到栈上字节数组，`rd32` 逐字段取，不强转结构体指针）：必须区间在文件内，记 `strOff/strSize`；`shstrndx != 0` 且 `strSize > 0`。
4. 顺序遍历 `i = 0..shnum-1` 读每个 40B `Shdr`：
   - 校验每个 `sh_name` 对应字符串在 `.shstrtab` 内 NUL 结尾：从 `sh_name < strSize` 起按最多 32B 小块 `readAt` 扫描，在 `strSize - sh_name` 字节内必须遇到 `0`，否则 `ACT_META_ERR_SHSTR`。仅当 `sh_name` 精确等于 `".act.meta"` 或 `".act.icon"`（比较含结尾 NUL 的 10B / 11B）时记录该节索引、计数与字段。
   - 同名计数 `>1` 立即返回 `ACT_META_ERR_DUP_SECTION`（不继续猜哪份是真的）。
5. 对找到的目标节校验：
   - `sh_type == SHT_PROGBITS(1)`，否则 `SECTION_TYPE`。
   - `!(sh_flags & SHF_ALLOC(0x2))`，否则 `SECTION_ALLOC`。
   - `sh_addr == 0`，否则 `SECTION_ADDR`。
   - `[sh_offset, sh_offset + sh_size)` 在文件内，且**不与任何 `PT_LOAD` 的 `[p_offset, p_offset+p_filesz)` 区间重叠**：`!(secOff + secSz <= segOff || segOff + segFilesz <= secOff)`（用先减后比避免溢出）。重叠报 `SECTION_IN_LOAD`。
   - `.act.meta` 的 `sh_size` 在 `[2, ACT_META_MAX_BYTES]` 内；`.act.icon` 的 `sh_size == ACT_ICON_BYTES(200)`；违反报 `SECTION_SIZE`。
6. 用 `readAt` 把 `.act.meta`（≤2048B）和 `.act.icon`（200B）分别读入固定缓冲（`uint8_t metaBuf[2048]`、`uint8_t iconBuf[200]`，栈上合计约 2.7KB）后解析；`iconOut` 仅在 200B 图标确认存在且合法时拷贝。按上节 `META_ONLY`/`ICON_ONLY` 规则输出组合状态。

#### `.act.meta` JSON Schema 与严格解析规则

| 字段 | 类型 | 必填 | 严格约束 |
|---|---|---|---|
| `format_version` | integer | 是 | 必须 `==1`；词法只允许 `-?(0|[1-9][0-9]*)`（本字段另要求非负），拒绝 `01`、`+1`、`1.0`、`1e0`、`"1"` |
| `id` | string | 是 | `^[a-z0-9_]{2,32}$`（解码后长度 2..32，逐字符 `a-z/0-9/_`；`\u0061` 解码为 `'a'` 合法，含 `\u0000` 非法） |
| `name` | string | 是 | 解码后 UTF-8 字节长 `1..64`，非空，不得含任何 `<0x20` 或 `0x7F` 控制字符（含 `\n`/`\t`） |
| `version` | string | 是 | 解码后字节长 `1..32`，每字节属于 `[A-Za-z0-9.+-]` |
| `author` | string | 否（默认 `""`） | UTF-8 `0..64B`，不得含控制字符（含 `\n` 拒绝；只有 description 特批 `\n`） |
| `description` | string | 否（默认 `""`） | UTF-8 `0..256B`，允许 `\n`（`0x0A`），其他 `<0x20` 与 `0x7F` 控制字符拒绝 |
| `entry` | string | 否（默认 `"act_module_entry"`） | 若存在必须严格等于 `"act_module_entry"`，否则 `ACT_META_ERR_ENTRY` |
| `abi` | integer | 是 | 整数语法且必须 `== ACT_MODULE_API_VERSION`（当前 1），否则 `ACT_META_ERR_ABI` |
| `icon` | string | 否（默认 `"inline:.act.icon"`） | 若存在必须等于 `"inline:.act.icon"`，否则 `ACT_META_ERR_ICON_FIELD` |

示例（UTF-8、无 BOM、无结尾 NUL，字节数 ≤2048）：

```json
{"format_version":1,"id":"hello_demo","name":"Hello Demo","version":"1.0.0","author":"activitized","description":"示例 ELF 应用\n使用 ActModuleApi","entry":"act_module_entry","abi":1,"icon":"inline:.act.icon"}
```

通用 JSON 解析器（同一翻译单元内供 `store_proto.cpp` 复用：把 tokenizer/parser 核心声明放在内部共用纯头？为避免再多一对业务文件，**将通用切片 JSON 扫描器作为 `act_meta.h` 底部的 `namespace actjson` 纯 C++ 接口导出**，`store_proto.cpp` 直接 `#include "act_meta.h"` 复用，绝不复制第二份 JSON 解析器）：

`actjson` 最小可复用接口：
```cpp
namespace actjson {
struct Slice { const uint8_t* p; uint32_t n; };
struct Parser { /* 固定字段：输入 Slice、pos、depth、KeyRef seen[128]、keyCount 等，全 POD */ };
bool init(Parser& p, const uint8_t* data, size_t len);   // 拒绝 BOM/原始 NUL，跳空白
bool nextTopObjectEnd(Parser& p);                        // 确认顶层 { ... } 后只剩空白并到 EOF
// 面向 object 的游标：每步读出下一个键（原始键 Slice）与值起点，由调用方根据键名读取或跳过值
bool nextMember(Parser& p, bool& hasMember, Slice& keyOut, size_t& valuePosOut);
bool readString(Parser& p, size_t& pos, char* out, size_t cap, size_t& outLen, bool* isString);
bool readInt(Parser& p, size_t& pos, int64_t& out);      // 严格整数语法 + 溢出检查
bool skipValue(Parser& p, size_t& pos);                  // 任意合法 JSON 值（深度<=16，完整校验字符串/数字/数组/对象）
}
```
- `Parser` 内重复键检测用 `KeyRef { uint32_t off; uint16_t rawLen; uint32_t hash; } seen[128]` 扁平栈：进入对象记录 `base=keyCount`，对象内每个键计算**解码后字节流**的 FNV-1a 与长度，先与当前作用域 `seen[base..keyCount)` 比对，hash+len 相同时逐字节解码精确比对防哈希碰撞，命中则返回 `JSON_DUP_KEY`；离开对象 `keyCount=base`。活动键上限 128（正常 meta 最多 9 个键、索引条目最多 7 个键），超限报 `JSON_DEPTH`/复杂度错误。嵌套对象每层消耗 `depth`（最大 16），栈帧只保存 `base`（`uint16_t stackBase[16]`）。
- UTF-8 校验：对原始输入中的字符串未转义字节和 `\uXXXX` 生成的码点统一检查：拒绝 overlong（`C0/C1`、`E0` 次字节 `<A0`、`F0` 次字节 `<90`）、拒绝 UTF-16 代理区原始编码（`ED` 次字节 `>=A0`）、拒绝 `>U+10FFFF`（`F4` 次字节 `>8F`、`F5..FF`）；`\uD800..\uDBFF` 必须紧跟 `\uDC00..\uDFFF` 并合成 U+10000..U+10FFFF 的 4 字节 UTF-8，孤立低代理或缺低代理一律拒绝。原始字节 `0x00` 或字符串内未转义的 `<0x20` 控制字节一律拒绝。标准转义 `\" \\ \/ \b \f \n \r \t` 全支持；未知转义 `\x` 拒绝。
- 顶层结束允许任意合法 JSON 空白（`0x20/09/0A/0D`），但 `{} {}` 或尾部垃圾字节一律 `ACT_META_ERR_JSON_TRAILING`（索引解析同理报 `STORE_ERR_INDEX_JSON`）。未知字段名合法且值通过 `skipValue` 完整语法校验即可忽略。

#### `.act.icon` 规范

- 40×40 1-bit，每行 5 字节（`ICON_STRIDE=5`），共 200 字节；行内 **MSB（`0x80`）为最左像素**，bit=1 为前景（黑）。
- 与 `kIconData`/`Adafruit_GFX::drawBitmap(x, y, icon, 40, 40, 1)` 位序完全一致（40px 宽天然按 5 字节对齐无跨字节像素）。
- 绘制详情大图标前先 `c.fillRect(x, y, 40, 40, 0)` 清底，再 `c.drawBitmap(x, y, icon, 40, 40, 1)`；无合法内嵌图标时用 `uiIcon(c, IC_BOLT, cx, cy, 1)` 或 `IC_FOLDER` 兜底，不联网下载图标。

#### 分级兼容与安装/导入策略落地表

| 解析结果 + `elfModuleInspectFile` 预检 | 列表/详情展示（名称、图标、标记） | `elfrun` 裸运行 | 导入安装 | 商店安装/更新 |
|---|---|---|---|---|
| `ACT_META_NO_EMBED`（裸 ELF） | 名称=文件基名（去 `.elf`）、内置兜底图标、`verified` 决定“可运行/预检失败” + 标“未封装” | 允许经 `elfrun` 二次确认（预检过才放行） | 拒绝（提示缺内嵌元数据/图标） | 拒绝 |
| `ACT_META_META_ONLY` | 用 `outMeta.name/version` + 内嵌 meta 有效标记 + 标“元数据不全（缺图标）”、兜底图标 | 按裸 ELF 规则允许 | 拒绝 | 拒绝 |
| `ACT_META_ICON_ONLY` | 名称=文件基名、可显示有效内嵌图标 + 标“元数据不全（缺描述）” | 按裸 ELF 规则允许 | 拒绝 | 拒绝 |
| `ACT_META_INVALID`（含单节自身坏、重复节、ALLOC、进 PT_LOAD 等） | **只用文件基名与全 0 清空后的兜底图标** + 标“元数据损坏/无效”；显示具体原因短语 | 机器码预检 `verified=true` 时不被元数据坏阻塞，但确认页提示“内嵌元数据无效，按未封装 ELF 处理” | 拒绝 | 拒绝 |
| `ACT_META_OK` 但 `verified=false` | 合法名称/图标/版本 + 红字标记“预检失败” | `elfrun` 原有 `!verified` 禁止逻辑 | 拒绝 | 拒绝 |
| `ACT_META_OK` 且 `verified=true` | 完整显示 | 允许（仍二次确认） | 允许（若 `meta.id` 对应规范目标） | 允许 |

注意：`elfrun` 详情页若发现 `ACT_META_INVALID` 要在 `verify_text` 后附加一句“内嵌元数据无效，按未封装 ELF 处理”（只读元数据，不影响预检布尔值本身），`elfrun` 是否接入这一步由 T4 在 `elf_runner.cpp` 顺带完成（仅调只读 `appPkgReadEmbedded`，不调运行）。

### 3.4 `src/store_proto.h/.cpp` — 商店索引、URL、SHA 与可注入事务核心

#### 常量与索引结构

```cpp
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "act_meta.h"

#ifndef STORE_INDEX_MAX_BYTES
#define STORE_INDEX_MAX_BYTES 32768u
#endif
#ifndef STORE_INDEX_MAX_ITEMS
#define STORE_INDEX_MAX_ITEMS 64
#endif
#ifndef STORE_MAX_PKG_BYTES
#define STORE_MAX_PKG_BYTES 524288u     // 512KB；硬上限 <=1MB
#endif
#ifndef APP_PKG_MAX
#define APP_PKG_MAX 32
#endif

#define STORE_ABS_MAX_PKG_BYTES 1048576u // 与 module_elf.cpp kMaxElfFileBytes=1MB 对齐
#define STORE_INDEX_TIMEOUT_MS 15000u
#define STORE_PKG_TIMEOUT_MS 20000u
#define STORE_MAX_REDIRECTS 3
#define STORE_URL_MAX 512
#define STORE_MIN_PKG_BYTES 52u

#define STORE_GH_DEFAULT_OWNER "fzsz-mrjiang32"
#define STORE_GH_DEFAULT_REPO "activitized-esp32"
#define STORE_GH_DEFAULT_REF "main"
#define STORE_PROXY_DEFAULT "https://gh-proxy.com/"
#define STORE_PROXY_BACKUP  "https://ghproxy.net/"

static_assert(STORE_MAX_PKG_BYTES >= 4096u && STORE_MAX_PKG_BYTES <= STORE_ABS_MAX_PKG_BYTES,
              "store package byte limit out of range");
static_assert(STORE_INDEX_MAX_BYTES >= 1024u && STORE_INDEX_MAX_BYTES <= 65536u,
              "store index max bytes range");
static_assert(STORE_INDEX_MAX_ITEMS >= 4 && STORE_INDEX_MAX_ITEMS <= 128,
              "store index max items range");
static_assert(APP_PKG_MAX >= 16 && APP_PKG_MAX <= 64, "app package scan cap range");
static_assert(STORE_URL_MAX >= 256 && STORE_URL_MAX <= 1024, "store url buffer size");

struct StoreItemMeta {               // size 放最前保证 4B 对齐布局跨 x86/Xtensa 一致
  uint32_t size;                     // offset 0
  char id[33];                       // offset 4
  char name[65];                     // offset 37
  char version[33];                  // offset 102
  char author[65];                   // offset 135
  char description[129];             // offset 200：索引 description 完整校验<=256B后安全截到<=128B UTF-8 边界
  char sha256Hex[65];                // offset 329：解析时归一为小写 64 hex + NUL
};                                   // 尾部补 2B 对齐，sizeof == 396
static_assert(sizeof(StoreItemMeta) == 396, "StoreItemMeta layout size");
static_assert(__builtin_offsetof(StoreItemMeta, id) == 4 &&
              __builtin_offsetof(StoreItemMeta, description) == 200 &&
              __builtin_offsetof(StoreItemMeta, sha256Hex) == 329, "StoreItemMeta offsets");
```

`StoreErr` 枚举（全部 `uint16_t`，`STORE_OK=0`，其余正数递增）：

```cpp
enum StoreErr : uint16_t {
  STORE_OK = 0,
  STORE_ERR_ARG, STORE_ERR_URL_SCHEME, STORE_ERR_PROXY, STORE_ERR_URL_PART, STORE_ERR_URL_TOO_LONG,
  STORE_ERR_ID, STORE_ERR_INDEX_SIZE, STORE_ERR_INDEX_JSON, STORE_ERR_INDEX_FORMAT,
  STORE_ERR_INDEX_ITEMS, STORE_ERR_INDEX_DUP_ID, STORE_ERR_ITEM_FIELD, STORE_ERR_SIZE_VALUE,
  STORE_ERR_SHA_FORMAT, STORE_ERR_SD_NOT_READY, STORE_ERR_DIR,
  STORE_ERR_HTTP, STORE_ERR_REDIRECT, STORE_ERR_DOWNLOAD, STORE_ERR_TIMEOUT, STORE_ERR_TOO_LARGE,
  STORE_ERR_SIZE_MISMATCH, STORE_ERR_SHA256_MISMATCH, STORE_ERR_ELF_PRECHECK,
  STORE_ERR_META_MISSING, STORE_ERR_META_INVALID, STORE_ERR_ABI,
  STORE_ERR_META_ID, STORE_ERR_META_VERSION, STORE_ERR_META_NAME,
  STORE_ERR_SOURCE_PATH, STORE_ERR_PART_OPEN, STORE_ERR_PART_WRITE,
  STORE_ERR_BACKUP_RENAME, STORE_ERR_COMMIT_RENAME, STORE_ERR_ROLLBACK, STORE_ERR_UNINSTALL,
  STORE_ERR_COUNT
};
static_assert(STORE_OK == 0 && STORE_ERR_COUNT > 1 && STORE_ERR_COUNT <= 64, "StoreErr range");
const char* storeErrText(StoreErr e); // 中文可读短语，UI notice 直接拼接细节
```

#### URL 与路径纯函数

```cpp
bool storeValidateOwnerRepoRef(const char* owner, const char* repo, const char* ref);
bool storeBuildRawIndexUrl(const char* owner, const char* repo, const char* ref,
                           char* out, size_t outCap);
bool storeBuildRawPkgUrl(const char* owner, const char* repo, const char* ref, const char* id,
                         char* out, size_t outCap);
bool storeBuildUrl(const char* proxyPrefix, const char* rawUrl, char* out, size_t outCap);

bool storeIsValidId(const char* id);               // 转调 actMetaIdValid
bool storeIsSafeAppPath(const char* appPath, bool requireElfSuffix);
bool storePkgAppPath(const char* id, char* out, size_t cap);      // /.act.data/modules/<id>.elf
bool storePkgPartPath(const char* id, char* out, size_t cap);     // 同目录 .elf.part
bool storePkgBakPath(const char* id, char* out, size_t cap);      // 同目录 .elf.bak
bool storeSha256HexToBytes(const char* hex, uint8_t out32[32]);   // 64 hex，大小写均收，非 hex 拒绝
bool storeHexEqualsIgnoreCase(const char* a, const char* b64);    // 归一比较
```

规则细则：
1. `owner`/`repo`：`1..64` 字节，字符集 `[A-Za-z0-9._-]`，不等于 `"."` 或 `".."`；`ref`：`1..128` 字节，字符集 `[A-Za-z0-9._/-]`，不以 `'/'` 开头/结尾、不含 `"//"`、**不含子串 `".."`**、不含 `'\\'`、空格、控制符、`?`、`#`、`@`、`%`（保守拒绝 `%` 编码绕过）。`id` 用 `^[a-z0-9_]{2,32}$`，因此永远不可能含 `/` 或 `.`。
2. `rawIndexUrl` 精确拼 `https://raw.githubusercontent.com/<owner>/<repo>/<ref>/store/index.json`；`rawPkgUrl` 精确拼 `https://raw.githubusercontent.com/<owner>/<repo>/<ref>/store/packages/<id>.elf`（URL 中只出现固定 host 与已验证 token，无索引自由 URL 字段）。
3. `storeBuildUrl`：
   - 校验 `rawUrl` 非空、以 `https://` 开头、长度 `< STORE_URL_MAX`、不含空白/控制/`#`/`?` 后的异常注入（允许正常 path 字符，拒绝含路径段 `..`），否则 false。
   - `proxyPrefix` 先做首尾 ASCII 空白 trim（首尾 trim 后内部不得含空白或控制字符）；为空 → 原样复制 `rawUrl` 到 `out` 返回 true（**直连模式**）。
   - 非空代理：必须以 `https://` 开头（拒绝 `http://`、`ftp://`）；长度 ≤128；不得包含 `"raw.githubusercontent.com"`，也不得包含 `"/store/"` 或目标仓库路径片段（防把完整下载 URL 误贴进前缀）；去掉末尾所有 `'/'` 再补恰好 1 个 `'/'` 得 `normProxy`。
   - 幂等：若 `rawUrl` 已经以 `normProxy` 前缀开头 → 直接原样返回 `rawUrl`（第二次调用 `build(p, build(p, raw))` 因此精确等于单次结果，不会变成 `https://gh-proxy.com/https://gh-proxy.com/...`）。
   - 否则拼 `normProxy + rawUrl`（例：`https://gh-proxy.com/https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/index.json`）。
   - 所有出口最终断言式自检：`out` 以 `https://` 开头、不以 `https://https://` 开头、总长 `< outCap`，写入 NUL；任一项失败清空 `out[0]=0` 并返回 false。
4. `storeIsSafeAppPath(p, true)`：首字符 `'/'`；不以 `"/sdcard"` 为前缀（避免混挂载点）；逐段检查非空且不等于 `".."` 和 `"."`（允许普通目录名含 `.` 但路径段不能恰好是 `..`，且拒绝反斜杠、控制字符）；以 `.elf` 结尾（后缀比较不区分大小写，但安装目标统一小写 `.elf`）。

#### 索引解析接口与规则

```cpp
bool storeIndexParse(const uint8_t* data, size_t len,
                     StoreItemMeta* outItems, uint16_t maxItems,
                     uint16_t& outCount, StoreErr& err);
```
- `outCount=0` 初始化；`data==nullptr || len==0 || len>STORE_INDEX_MAX_BYTES` → `STORE_ERR_INDEX_SIZE`（`len==0` 也可归 JSON，测试固定为 `INDEX_SIZE` 以便断言）。
- 复用 `actjson` 切片解析器（拒绝 BOM、原始 NUL、坏 UTF-8、重复键、超深/超活动键、尾垃圾）：顶层必须 object；`format_version` 必填整数 `==1`（否则 `STORE_ERR_INDEX_FORMAT`）；`packages` 必填数组（否则 `STORE_ERR_INDEX_FORMAT`）。
- 数组元素个数 `0..STORE_INDEX_MAX_ITEMS` 且 `<= maxItems`，否则 `STORE_ERR_INDEX_ITEMS`；**空数组合法**，UI 显示“商店暂无应用”。`maxItems` 由调用方传 `STORE_INDEX_MAX_ITEMS`（测试可传更小值验证上限）。
- 每个元素必须 object；必填 `id/name/version/size/sha256`；可选 `author/description` 规则同 `.act.meta`（`description` 完整校验 ≤256B 后只把前 ≤128B 且不切 UTF-8 码点的预览写进 `description[129]`）。`size` 必须整数词法且 `52 <= size <= STORE_MAX_PKG_BYTES`（负数、0、超上限、浮点、字符串均 `STORE_ERR_SIZE_VALUE`）。`sha256` 必须 64 位 hex（大小写容忍并转小写，长度 63/65 或非 hex 报 `STORE_ERR_SHA_FORMAT`）。`id`/`name`/`version` 复用与 meta 完全相同的校验函数（报 `STORE_ERR_ITEM_FIELD`）。
- 数组内两两比对 `id`（`n<=64`，O(n²) 最多 2016 次 `actjson` 内部无 libc 依赖的字符串比较），重复报 `STORE_ERR_INDEX_DUP_ID`。
- 未知字段（**包括有人塞进来的 `"url"`、`"path"` 字段**）通过 `skipValue` 语法校验后**完全忽略、绝不存储、绝不使用**。单测专门构造带 `"url":"http://evil/..."` 的合法条目，断言解析通过但后续下载请求的 URL 仍是 `storeBuildRawPkgUrl` 拼出的固定 HTTPS 地址。

#### VFS、下载器与预检钩子接口（纯 C 函数表，零 new/STL/Arduino 依赖）

```cpp
typedef void* PkgFd;  // 不透明文件句柄（固件适配层存 fd 整数值或堆对象指针，x86 测试存 fd 转换值）

struct PkgFs {
  void* ctx;
  bool     (*ready)(void* ctx);
  bool     (*ensureDir)(void* ctx, const char* appDir);         // 递归 mkdir，已存在视为成功
  bool     (*exists)(void* ctx, const char* appPath);
  int64_t  (*size)(void* ctx, const char* appPath);             // 不存在/失败返回 -1
  PkgFd    (*openRead)(void* ctx, const char* appPath);
  PkgFd    (*openWriteTrunc)(void* ctx, const char* appPath);   // 只允许由核心对 .part 路径调用
  int32_t  (*read)(void* ctx, PkgFd fd, uint8_t* dst, uint32_t len);   // 返回实读，0=EOF，<0=错
  int32_t  (*write)(void* ctx, PkgFd fd, const uint8_t* src, uint32_t len); // 返回实写，<0=错
  bool     (*close)(void* ctx, PkgFd fd);
  bool     (*rename)(void* ctx, const char* fromApp, const char* toApp);
  bool     (*remove)(void* ctx, const char* appPath);
};

struct StoreByteSink {
  void* ctx;
  bool (*write)(void* ctx, const uint8_t* data, uint32_t len);
};
struct StoreDownloadResult {
  bool ok;                 // 完整传输成功且收到 200
  uint32_t httpStatus;     // 最终 HTTP 码（网络未通则 0）
  uint32_t receivedBytes;  // 实际交给 sink 或读到的字节数
  bool timedOut;
  StoreErr err;            // ok=false 时原因（HTTP/REDIRECT/DOWNLOAD/TIMEOUT/TOO_LARGE/PART_WRITE）
};
struct StoreDownloader {
  void* ctx;
  // 只请求 https:// URL；maxBytes 为硬上限；timeoutMs 为整个请求(含跳转)总预算
  StoreDownloadResult (*get)(void* ctx, const char* httpsUrl, uint32_t maxBytes,
                             uint32_t timeoutMs, StoreByteSink* sink);
};

struct StoreInspectHooks {
  void* ctx;
  bool (*elfPrecheck)(void* ctx, const char* appPath); // 只读预检，绝不执行入口
  ActMetaStatus (*readMeta)(void* ctx, const char* appPath,
                            ActPkgMeta& meta, uint8_t icon[ACT_ICON_BYTES],
                            ActMetaErr& metaErr);       // 返回 ACT_META_OK 才可用于安装
};

enum StoreInstallKind : uint8_t { STORE_INST_NEW = 0, STORE_INST_UPDATED = 1, STORE_INST_SAME = 2 };
struct StoreInstallReport {
  StoreErr err;              // STORE_OK 表示成功或幂等命中
  uint8_t kind;              // StoreInstallKind
  uint32_t installedSize;
  char message[128];         // 中文可读结果/错误细节，始终 NUL 结尾
};

bool storeInstallItem(const StoreItemMeta& item, const char* finalPkgUrl,
                      PkgFs& fs, StoreDownloader& dl, StoreInspectHooks& hooks,
                      StoreInstallReport& report);

bool storeImportLocal(const char* sourceAppPath,
                      PkgFs& fs, StoreInspectHooks& hooks,
                      StoreInstallReport& report);

bool storeCommitPart(PkgFs& fs, const char* id, StoreInstallReport& report); // .part->.bak->.elf

typedef uint8_t PkgRecoveryAction; // 0=NONE 1=REMOVE_PART 2=REMOVE_BAK 3=REMOVE_PART_AND_BAK 4=RESTORE_BAK
PkgRecoveryAction storeRecoveryDecide(bool targetExists, bool partExists, bool bakExists);
// 规则：target 不存在且 bak 存在 -> RESTORE_BAK(4)；target 存在且 bak 存在 -> REMOVE_BAK(2)；
//       target 不存在且无 bak 但 part 存在 -> REMOVE_PART(1)；无残留 -> NONE(0)。
//       注意 RESTORE_BAK 后由调用方再执行一次检查：若此时仍有 part（理论上恢复前可先清 part）则无 part。
//       为避免组合歧义，固件遍历恢复顺序固定：先删同 id 残留 .part，再按 target/bak 决定 4 或 2。

bool storeUninstallPackage(const char* fileNameInModuleDir, PkgFs& fs, StoreInstallReport& report);
```
（恢复动作简化为 5 值枚举并加 `static_assert` 锁定 0..4 区间；调用方先对孤儿 `.part` 执行 `REMOVE_PART`，所以不会出现“恢复 bak 与清 part 顺序矛盾”。）

#### 安装与导入的确定性状态机（同一套核心，所有失败收口到统一清理函数）

**A. 商店安装 `storeInstallItem`**：

1. 入参清零初始化 `report`（`report.message[0]=0`）。先检查 `item.id/version/size/sha256` 自身仍合法（防止调用方绕过索引解析直接构造坏结构体）、`finalPkgUrl` 以 `https://` 开头。`fs.ready(ctx)` 为 false → `STORE_ERR_SD_NOT_READY` 返回（**下载器调用次数为 0**）。`fs.ensureDir` 确保 `/.act.data` 与 `/.act.data/modules/`（逐层 mkdir）存在。
2. 计算规范路径 `target=/.act.data/modules/<id>.elf`、`part=<...>.elf.part`、`bak=<...>.elf.bak`。开始任何写入前先清理旧残留：若 `part` 存在则 `remove(part)`（失败报 `STORE_ERR_PART_OPEN`），不随意动 `.bak`（若遗留 `.bak` 且 `target` 不存在先恢复 `.bak`，若 `target` 存在则删旧 `.bak`）。
3. **去重快捷路径**：若 `target` 存在且 `size(target)==item.size`，分块算 `target` 的 SHA-256 等于 `item.sha256` 且 `readMeta(target)==ACT_META_OK` → 填 `kind=STORE_INST_SAME`、`message="已安装相同版本（无需重复下载）"` 返回成功（不发包请求）。
4. 删除可能残留的旧 `part` → `openWriteTrunc(part)` 失败报 `STORE_ERR_PART_OPEN`。建立栈上 sink 上下文 `{PkgFs* fs; PkgFd fd; bool failed; StoreErr writeErr;}`（`fd` 为纯 POD 句柄值），sink 回调循环处理短写直到本次 chunk 写完或返回 false，累计字节超过 `maxBytes` 立即拒绝。
5. 调 `dl.get(dl.ctx, finalPkgUrl, STORE_MAX_PKG_BYTES, STORE_PKG_TIMEOUT_MS, &sink)`；随后**无条件先 `fs.close(fd)` 并标记 fd 已关**（固件句柄必须 close 后 FATFS 目录项与文件长度才最终落盘）。任一下载失败/回调写失败跳到统一 `fail:` 清理：
   - HTTP 非 200（含 403/404/500）→ `STORE_ERR_HTTP`（`message` 附 HTTP 码）；
   - 重定向超限或非 HTTPS 跳转 → `STORE_ERR_REDIRECT`（或 `URL_SCHEME`）；
   - `timedOut` → `STORE_ERR_TIMEOUT`；
   - 字节数超过上限 → `STORE_ERR_TOO_LARGE`；
   - 状态 200 但中途断开只给一半字节 → 落入步骤 6 的 `STORE_ERR_SIZE_MISMATCH`。
6. 核对大小：`receivedBytes == item.size` 且 `fs.size(part) == (int64_t)item.size`，同时满足 `52 <= size <= STORE_MAX_PKG_BYTES`，否则 `STORE_ERR_SIZE_MISMATCH`。
7. 核对 SHA-256：用 `fs.openRead(part)` + 1024B 栈上缓冲分块读入 `ssh::Sha256::update`，EOF 后确认累计字节等于 `item.size` 再 `finish(digest)`；与 `storeSha256HexToBytes(item.sha256Hex)` 的 32B 逐字节比较（可用异或累计差值做常数时间比较），不等 → `STORE_ERR_SHA256_MISMATCH`。
8. 内容预检与一致性：`hooks.elfPrecheck(hooks.ctx, part)` 为 false → `STORE_ERR_ELF_PRECHECK`；`hooks.readMeta(hooks.ctx, part, ...)` 必须严格等于 `ACT_META_OK`（`NO_EMBED`→`STORE_ERR_META_MISSING`，其余非 OK→`STORE_ERR_META_INVALID`，ABI 错在 meta 解析内报 `ACT_META_ERR_ABI` 映射为 `STORE_ERR_ABI`）；再比对 `meta.id == item.id`（否则 `STORE_ERR_META_ID`）、`meta.version == item.version`（`STORE_ERR_META_VERSION`）、`meta.name == item.name`（`STORE_ERR_META_NAME`）。
9. 全部通过后调用内部 `commitPartUnlocked`（公开包装为 `storeCommitPart`）。成功后写 `report.kind = target之前存在 ? UPDATED : NEW`（在第 2 步记录 `hadTarget`）、`message="安装成功"` 或 `"更新成功"`。**纯核心不直接调 Arduino 的 `modulesScan()`**：由 UI/适配层在返回成功后调用 `modulesScan()` 并刷新 `appPkgsScan`，保持纯核心 QEMU/x86 可跑。
10. **统一失败清理函数**（只在一个地方实现，所有失败分支 `return failWith(...)` 调用，绝不裸 `return false;` 泄漏 `.part`）：
    - 若 `fd` 还开着先 `close`；
    - 若 `part` 仍存在则 `remove(part)`；
    - 若之前已把旧 `target` 改名成 `bak`（只有步骤 9 提交阶段可能发生），且 `target` 当前不存在而 `bak` 存在 → 立即 `rename(bak, target)` 回滚；回滚成功后再清 `part`。
    - 保证提交前/提交失败的正常单点故障测试后：原 `target` 字节哈希与安装前完全一致（首次安装原本无 `target` 则仍不存在），目录中 `.part` 数=0、`.bak` 数=0。

**B. `.bak` 提交四步（对应 PRD 4.5 / 5.5）**：

```text
前置：part 已关闭句柄且 size > 0
1. 若 target 不存在：
     rename(part, target) 成功 -> 完成；
     失败 -> 删 part，报 STORE_ERR_COMMIT_RENAME（无旧文件可丢）。
2. 若 target 已存在：
     若残留 bak 存在：先 remove(bak)；失败 -> 中止，清 part，target 原封不动。
     rename(target, bak) 失败 -> 中止，清 part，target 原封不动，报 STORE_ERR_BACKUP_RENAME。
     rename(part, target)：
       - 成功：remove(bak)（若一次失败重试至多 3 次；仍失败记录非致命告警到 message 但 target 已是新包，
                 测试标准 VFS 下必为 0 bak）；
       - 失败：立即 rename(bak, target) 回滚（回滚自身注入双故障属于极端二次硬件损坏，单测对“仅步骤3失败、
                 回滚正常”断言旧包字节 100% 恢复），再清理仍存在的 part，报 STORE_ERR_COMMIT_RENAME（若回滚
                 失败才报 STORE_ERR_ROLLBACK 并如实说明需要人工恢复 bak）。
```

> 选择理由：FATFS/newlib `rename` 在目标已存在时不保证 POSIX 覆盖语义（`store.cpp:147-152` 直接透传 `rename` 返回值），因此“先备份改名腾位、再提交新名”是同文件系统内最稳做法。`.part`、`.bak`、正式文件**全部放在同一目录 `/.act.data/modules/`**，绝不跨目录 rename（FATFS 跨目录 rename 可能不支持或非原子）。

**C. 本地导入 `storeImportLocal`**：

1. 校验 `sourceAppPath` 通过 `storeIsSafeAppPath(..., true)`，且 `fs.exists`；`size` 在 `52..STORE_MAX_PKG_BYTES`。
2. 对源文件直接跑 `hooks.elfPrecheck` 与 `hooks.readMeta`：必须 `ACT_META_OK`（裸 ELF、缺一节、损坏 meta、ABI 不符一律拒绝且**不创建任何目标文件**）。得 `srcMeta.id`，拼规范目标 `target = ACT_MODULE_DIR + srcMeta.id + ".elf"`。
3. **自路径幂等**：比较规范化后的源应用路径（统一去掉重复 `'/'` 后字符串相等）与 `target`：相等 → 直接报成功提示“该包已在应用管理中，无需重复导入”，**完全不创建 `.part`**。
4. 不同路径：`openRead(source)` + `openWriteTrunc(part)` 用 1024B 缓冲循环分块拷贝（累计 ≤ `STORE_MAX_PKG_BYTES`，写失败进统一清理），双端关闭后核对 `part` 字节数等于源 `size`，**再对 `part` 重跑一次 `elfPrecheck` 与 `readMeta`（防拷贝期间源被改/半读）**，通过后走同一个 `commitPartUnlocked`（因此本地导入自动获得同 id `.bak` 覆盖更新保护）。成功后 UI 调 `modulesScan()`。源目录原文件永不删除、永不修改。

**D. 卸载 `storeUninstallPackage`**：

- 只接受模块目录内的纯文件名参数：非空、`strlen <= 64`、不以 `.` 开头、不含 `'/'`、`'\\'`、`".."`、以 `.elf` 结尾（`report.err=STORE_ERR_ARG` 否则直接拒绝）。
- 拼精确 `appPath = ACT_MODULE_DIR + fileNameInModuleDir`，调 `fs.remove(appPath)`；删除失败或文件仍 `exists` 返回 `STORE_ERR_UNINSTALL`。
- 若该文件名基名部分满足合法 `id`（`fileName == id + ".elf"`），顺手清理对应的 `<id>.elf.part` 与 `<id>.elf.bak`（仅存在于模块目录内的固定拼接路径）。
- **绝不触碰用户最初导入来源目录的原始文件**（导入是复制，不是移动）；UI 删除成功后调 `modulesScan()` 与 `appPkgsScan()` 刷新，并清详情选中态回列表。

### 3.5 `src/store_net.h/.cpp` — 固件网络与 SD 适配层

头文件只暴露少量工厂与拉取函数，状态由 `AppMgrState` 持有或函数内 RAII 会话管理：

```cpp
#pragma once
#include <stdint.h>
#include "store_proto.h"

// 从已组好的最终 URL（storeBuildUrl 输出）拉取索引并解析到调用方提供的 items 缓冲
StoreErr storeFetchIndexHttps(const char* finalIndexUrl, StoreItemMeta* items,
                             uint16_t maxItems, uint16_t& outCount, char* errDetail, size_t cap);

// 返回绑定好固件实现的接口表（ctx 指向调用方持有的静态/实例内上下文或 nullptr 无状态）
PkgFs makeSdPkgFs();                         // ctx 可为 nullptr（内部只用无状态 SD/POSIX 函数）
StoreDownloader makeHttpsStoreDownloader();  // 包体流式 HTTPS GET -> sink（内部自行管理堆会话）

// 生产 StoreInspectHooks 的两个函数实现（供 appmgr 组表）
bool sdHookElfPrecheck(void* ctx, const char* appPath);
ActMetaStatus sdHookReadMeta(void* ctx, const char* appPath,
                             ActPkgMeta& meta, uint8_t icon[ACT_ICON_BYTES], ActMetaErr& metaErr);
```

实现要点：
1. **SD `PkgFs`**：`ctx` 为 `nullptr`，所有方法内部忽略 ctx，用无状态 POSIX API；每个入口先把应用层路径经 `toPosixSdPath` 转成 `/sdcard/...`（拒绝非 `'/'` 开头、含 `..` 段、含控制符路径）：
   - `ready` → `sdReady()`；
   - `ensureDir` → 逐级 `mkdir`（`/sdcard/.act.data` 若不存在先建，再建 `/sdcard/.act.data/modules`），`EEXIST` 视为成功；
   - `size` → `stat` 取 `st_size`；`exists` → `stat==0`；
   - `openRead` → `::open(p, O_RDONLY)`，失败返回 `nullptr`（或 `(PkgFd)(intptr_t)(fd)` 编码 fd+1 以区分 fd=0；推荐统一把 fd 存进固定小池槽位或 `(PkgFd)(intptr_t)(fd+1)`，`close` 解码减 1，零堆分配且支持多句柄）；
   - `openWriteTrunc` → `::open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644)`，**在函数入口断言路径以 `.part` 结尾**，非 `.part` 直接拒绝返回 nullptr（从接口层堵死适配器误写正式 `.elf`）；
   - `read/write` → 循环处理 `EINTR` 的 `::read/::write`；`close` → `::close`；`rename` → `::rename`（同目录 FATFS 原子改名，不用先 unlink 目标）；`remove` → `::unlink`（只用于文件，不对目录用）。
2. **索引拉取 `storeFetchIndexHttps`**：调 `httpsGetRaw(String(finalIndexUrl), "User-Agent: Activitized-ePaper\nAccept: application/json\n", body, &status, STORE_INDEX_TIMEOUT_MS)`；要求返回 true、`status==200`、`body.length()>0 && body.length()<=STORE_INDEX_MAX_BYTES`；再调 `storeIndexParse((const uint8_t*)body.c_str(), body.length(), ...)`。`String body` 仅索引使用，≤32KB 可控。错误时 `errDetail` 填 HTTP 码或 `storeErrText`。
3. **包流式下载器 `get`**（参考 `audio.cpp` 的 `AudioSrc` 教训：把 `WiFiClientSecure` + `HTTPClient` + `1024B` 读缓冲放进 `new` 出来的会话结构体 `HttpPkgSession`，**不放主任务栈上**，所有退出路径 `http.end(); secure.stop(); delete sess;`）：
   - 入口校验 `url` 以 `https://` 开头且 `WiFi.status()==WL_CONNECTED`，否则 `err=STORE_ERR_URL_SCHEME` 或 `STORE_ERR_DOWNLOAD` 返回 false（测试无 WiFi 的假下载器在纯层已注入，不会走到真机函数）。
   - 手动重定向循环 `int redirects=0;`：每次循环开始前计算剩余墙钟 `remainMs = STORE_PKG_TIMEOUT_MS - (millis()-t0)`，`remainMs==0` 报 `TIMEOUT`；`http.setTimeout(remainMs)`、`setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS)`、`setReuse(false)`，`collectHeaders(Location)`，`addHeader("User-Agent","Activitized-ePaper")`；`http.begin(secure, cur)` 前 `secure.setInsecure()`（与现有固件一致，README 如实说明）。
   - `int code = http.GET()`；若是 301/302/303/307/308：`redirects >= STORE_MAX_REDIRECTS(3)` 立即结束并报 `STORE_ERR_REDIRECT`（所以最多跟随 3 跳，第 4 次跳转直接拒绝）；读 `Location` 并 `http.end()`，解析 Location：绝对 `https://` 接受；以 `/` 开头（但不以 `//` 开头）用当前 URL 的 `https://host[:port]` origin 拼接；**`http://`、`//` 开头的协议相对 URL、裸相对串一律拒绝**；新 URL 必须重新通过 `https://` 检查，继续下一轮。
   - 非 200 → 填 `httpStatus=code`、`err=STORE_ERR_HTTP`、`ok=false` 结束。
   - 200：若 `http.getSize() > 0 && (uint32_t)http.getSize() > maxBytes` 立即判 `STORE_ERR_TOO_LARGE`；`stream = http.getStreamPtr()` 为空报错。循环读取：每次 `stream->available()>0` 读至多 1024B，`receivedBytes + n > maxBytes` 立即中止报 `TOO_LARGE`，否则 `sink->write`（失败立即报 `STORE_ERR_PART_WRITE`）；`stream->available()==0` 时若 `!http.connected()` 或底层 EOF 则结束读循环，否则 `delay(1)/yield()` 让出 CPU，并每轮检查 `millis()-t0 <= timeoutMs` 防超时挂死。
   - 读完后 `http.end(); secure.stop();`；若 `receivedBytes == 0` 且 `http.getSize() != 0` 等由核心步骤 6 的大小比对统一精确报错；下载器只要 200 且读流正常结束就返回 `ok=true`，**核心仍独立核对 `receivedBytes == item.size` 和落盘 `part` 大小**，所以“状态 200 但只发一半字节/多 1 字节”100% 被大小校验拦下。
4. 生产 `InspectHooks`：`elfPrecheck` 直接调 `elfModuleInspectFile(appPath, &sz, why)`（路径支持应用层 `/.act.data/...`，`module_elf.cpp` 自带 normalize）；`readMeta` 调 `module_elf` 新增的 `appPkgReadEmbedded`。

### 3.6 `module_elf.h/.cpp` 扩展：独立 `.elf` 扫描与 SD 元数据薄包装

不改 `ACT_MODULE_MAX=16`、`ActModuleInfo`、`modulesScan()`、`elfModuleInspectFile()`、`elfModuleRunFile()` 原有行为。追加：

```cpp
// module_elf.h 追加（在 #include <Arduino.h> 之后，包含 store_proto.h / act_meta.h）
#define APP_PKG_META_CAP 32 // 不使用，直接用 store_proto.h 的 APP_PKG_MAX

struct AppPkgEntry {                  // 精确 500B 布局，跨 32/64 位一致
  uint32_t fileSize;                  // offset 0
  char appPath[96];                   // offset 4："/.act.data/modules/<name>"
  char fileName[65];                  // offset 100：纯文件名 "<base>.elf"（<=64B）
  char id[33];                        // offset 165：合法 meta 时填 meta.id，否则空串
  char name[65];                      // offset 198：展示名（坏 meta 回退基名，绝不留脏串）
  char version[33];                   // offset 263
  uint8_t icon[ACT_ICON_BYTES];       // offset 296：仅合法 icon 存在时有效
  uint8_t metaStatus;                 // offset 496：ActMetaStatus
  uint8_t verified;                   // offset 497：elfModuleInspectFile 结果
  uint8_t hasIcon;                    // offset 498
  uint8_t stateTag;                   // offset 499：AppPkgTag
};
enum AppPkgTag : uint8_t {
  APP_PKG_TAG_READY = 0,     // meta+icon 齐全合法且 ELF 预检过
  APP_PKG_TAG_UNPACKED,      // 无内嵌节（未封装裸 ELF）
  APP_PKG_TAG_PARTIAL_META,  // 只有一节的元数据不全
  APP_PKG_TAG_BAD_META,      // 元数据损坏/重复节/ALLOC
  APP_PKG_TAG_ELF_BAD        // 元数据可展示但 ELF 预检未过
};
static_assert(sizeof(AppPkgEntry) == 500, "AppPkgEntry layout 500 bytes");

// 只读按应用层路径读内嵌节（POSIX lseek/read 实现 ActByteReader，只读头表与两节，不整文件入 RAM）
ActMetaStatus appPkgReadEmbedded(const char* appPath, ActPkgMeta& meta,
                                 uint8_t icon[ACT_ICON_BYTES], uint32_t& flagsOut,
                                 ActMetaErr& err);
// 独立扫描模块目录所有 .elf（<=max<=APP_PKG_MAX），忽略 .part/.bak/点开头的文件，按文件名升序排序
int appPkgsScan(AppPkgEntry* out, int max);
// 启动/挂载恢复：遍历模块目录内规范 id 的 .part/.bak，按纯函数 storeRecoveryDecide 处理残留，返回恢复条数
int appPkgRecoverTxns();
```

`appPkgsScan` 细节：
- `if (!out || max <= 0) return 0;` 未挂载 SD（`!sdReady()`）返回 0。
- POSIX `DIR* d = opendir((String(ACT_FS_ROOT) + "/modules").c_str())`（与 `module.cpp:74` 完全一致）；`readdir` 时跳过 `d_name[0]=='.'`（同时滤掉 `.`、`..` 与隐藏文件）、后缀非 `.elf`（不区分大小写即可，但规范名小写；`.elf.part`/`.elf.bak` 不以 `.elf` 结尾天然被滤）、文件名长度 `>64` 或含 `'/'`/`'..'` 的项；只收集到 `max`（UI 传 `APP_PKG_MAX=32`）。收集后用选择/插入排序按 `fileName` 字典序升序，保证单测和 UI 顺序稳定。
- 每个条目先填 `memset` 清零 + `appPath = ACT_MODULE_DIR + fileName`（检查总长 `<96`，模块目录前缀 19B + 64B 文件名 < 96B），再调 `elfModuleInspectFile` 得 `verified` 和 `fileSize`（预检失败但 `stat` 大小也可读时把真实文件大小填入），再调 `appPkgReadEmbedded`：
  - `OK` → 拷 `meta` 的 `id/name/version`（icon 在 `ACT_META_OK` 或 `ICON_ONLY` 时有效），按 `verified` 打 `READY` 或 `ELF_BAD`；
  - `NO_EMBED` → `name=基名`（去掉末尾 `.elf`），`TAG_UNPACKED`；
  - `META_ONLY` → 用 `meta.name/version/id`，`icon` 无，`TAG_PARTIAL_META`；
  - `ICON_ONLY` → `name=基名`，`icon` 有效且 `hasIcon=1`，`TAG_PARTIAL_META`；
  - `INVALID` → **绝不读 `outMeta`**（`appPkgReadEmbedded` 已清零），`name=基名`，无图标，`TAG_BAD_META`（若 `!verified` 详情同时显示 ELF 预检未过原因）。
- `appPkgReadEmbedded` 的 `ActByteReader` 实现：内部上下文 `{int fd; uint32_t size;}`，打开时把 `appPath` 转 POSIX `/sdcard` 路径并 `stat` 校验 `st_size` 在 `52..1MB`；`readAt` 检查 `off<=size && len<=size-off` 后用 `::lseek` + 循环 `::read`（处理 `EINTR` 和短读），返回前不会越文件尾读一个字节；函数所有出口关闭 fd。

### 3.7 `apps_remote.cpp` 认证与 ADB 修复落地方案

#### `RemoteState` 增量成员（避免与任何 `Button*` 同名，逐个或明确声明）

```cpp
// 在 RemoteState 现有成员后追加（保留原 5 个 fields 指针与所有 Button* 命名）：
uint8_t authMethod = SSH_AUTH_PASS;
bool authMenuOpen = false;
int authMenuSel = 0;
bool confirmClearKey = false;
String authNotice;      // PH_CFG 底部短提示，不与 Button* 重名
```

#### NVS `rmLoad` / `rmSave`（namespace 仍为 `"remote"`）

- PRD 1.3 正文规定键名为 **`"authMethod"`**（11 字节 < ESP32 NVS 15 字节键长上限；用户简报曾写 `authm`，本设计统一以 PRD 正文 `"authMethod"` 为准并在此处显式记录，详见第 5 节取舍）。
- `rmLoad`：`p.begin("remote", true)` 后 `uint8_t raw = p.getUChar("authMethod", 0xFF);`，读 `mode/host/user/pass/key/port` 后 `p.end()`；调纯函数 `s->authMethod = sshAuthMigrateMethod(raw, s->keyPath.length() > 0)`。
- 迁移写回与首次加载：若 `raw > 1`（旧版本无该键）立即以写模式 `Preferences w; w.begin("remote", false); w.putUChar("authMethod", s->authMethod); w.end();` 持久化一次。迁移为 `KEY` 后，`rmCreate` 原有加载私钥逻辑改为**先加载到临时 `KeyHolder tmp`**（或 `SshKey tmpKey` + 临时 alg/pubBlob）：`sshKeyLoadFile(s->keyPath, tmpKey)` 与 `sshKeyPublic(tmpKey, tmpAlg, tmpBlob)` 都成功才赋给 `s->key.key/s->key.alg/s->key.pubBlob`（`SshKey` 内部是 `std::vector/std::string` 可安全赋值/move，赋值后 `tmpKey.clear()`）；失败保持 `s->key.clear()`，**绝不把 `authMethod` 改回 PASS**，设 `s->authNotice = "私钥不可用，点此处理"`，认证行 label 显示错误。

#### `rmSyncLabels` 标签（统一由 `authMethod` + 真实加载态生成）

设局部 `bool keyOk = (s->key.key.type != SshKey::NONE && s->key.alg.size() > 0 && !s->key.pubBlob.empty());`（不把它和 `keyPath.length()` 写进同一个 `if` 条件，方便反模式规则零误伤）：

- 第 4 行（`fields[3]` 密码行）保持：`"密码: "` + (`pass.length()` ? `"********"` : `"未设置"`)，可追加当前标记让密码生效更醒目但控制宽度（用 `txtEllipsize` 190px 内由 Button 绘制自处理）：
  - PASS 且密码非空：`"密码: ********"`（或 `"密码: ********(当前)"`，长度在 `TF_SMALL` 190px 内足够，推荐加 `"(当前)"` 与 PRD 简报一致；Button 内部已有 ellipsize，亦可手动 `txtEllipsize` 不需要 Canvas 时保持短串）。
- 第 5 行（`fields[4]` 认证/密钥行）：
  - `PASS`：`"认证: 密码（点此更改）"`（对应 PRD 63 行文案）。
  - `KEY && keyOk`：取 `keyPath` 最后一个 `'/'` 后文件名，拼 `"认证: 私钥 "` + 文件名（过长由 Button ellipsize）。
  - `KEY && !keyOk`：`"私钥错误! 点此处理"`（不得只显示文件名假装正常）。

#### 第 5 行点击 `rmActivate(idx==4)` 与 `uiActionList` 弹层事件

- `idx==4` 且 `mode==RM_SSH`：不再直接跳文件选择，改为 `s->authMenuOpen=true; s->authMenuSel=0; s->confirmClearKey=false;` 返回。`rmUpdateFields` 完全不改 5 个 `CBox` 公式与 `s->panel.add(s->connectBtn)`，字面量 `"uiTabs(c, modes, 3, (int)mode)"` 一字不动。
- 绘制：`rmDraw` 在 `s->panel.draw(c)` 后若 `s->authMenuOpen` 则：
  ```cpp
  c.fillRect(4, 42, 192, 100, 0);
  const char* labels[3];
  labels[0] = "使用密码登录";
  labels[1] = "选择 SD 私钥";
  labels[2] = s->confirmClearKey ? "再点一次确认清除" : "清除已选私钥";
  uiActionList(c, labels, 3, s->authMenuSel, 48, 28);
  txtCenter(c, SCR_W / 2, 150, "当前方式以认证行为准", TF_SMALL); // 或显示简短状态
  uiFooterHint(c, "BOOT/PWR换项 · 确认执行 · 双击返回");
  ```
  `uiActionList` 内部框为 `(5, 48/76/104, 190, 26)`，`w>=40,h>=20`、`x+w<=200,y+h<=200` 全合规。
- `rmEvent` 处理顺序：键盘 → `authMenuOpen`（在进入 `s->panel.handle(e)` 之前拦截）→ TICK → 各页分支。菜单事件：
  - `BACK`：关菜单（若 `confirmClearKey` 只清确认标志）返回 `true`。
  - `KEY`：`authMenuSel=(sel+2)%3`；`KEY2`：`(sel+1)%3`；返回 `true`。
  - `CONFIRM` 或列表区 `TAP`（`e.y>=48 && e.y<48+3*28`，计算 `idx=(e.y-48)/28`）执行 `runAuthMenuAction(s, idx)`：
    - `0`（使用密码登录）：`authMethod=SSH_AUTH_PASS` → `rmSave(s)` → `rmSyncLabels(s)` → 关菜单，`authNotice="已切换为密码登录"`（已加载私钥保留在内存与 NVS 供以后切回）。**此处纯逻辑也补一个小函数或直接用状态字段赋值由单测覆盖迁移/清除**；切换 PASS 本身只是显式用户枚举选择。
    - `1`（选择 SD 私钥）：关菜单，`editField=-1`，检查 `if (!mgr.startActivity(Intent(IA_PICK_KEY, "files"), IR_PICK_KEY)) s->authNotice = "无法打开文件选择";`。
    - `2`（清除已选私钥）：第一次 `confirmClearKey=true` 并刷新 label（`uiActionList` 的 label 指向数组字符串，每次 draw 现构造 `const char* labels[3]` 即可动态变化）；第二次才组局部 `SshAuthKeyState st`（同下方 `shadow` 三字段赋值法）→ `sshAuthClearKey(st)` → 同步 `s->authMethod=st.authMethod; s->keyPath=st.keyPath; s->key.clear(); rmSave(s); rmSyncLabels(s);`（`rmSave` 把 NVS `"key"` 写空、`"authMethod"` 写 0），`authNotice="已清除私钥，改用密码"`，关菜单。

#### `rmOnResult` 的 `IR_PICK_KEY`（取代原 787-799 行）

- 先组纯逻辑影子副本（显式字段赋值 + 有界 `memcpy`，不用数组聚合初始化）：

  ```cpp
  SshAuthKeyState shadow;
  shadow.authMethod = s->authMethod;
  shadow.keyLoaded = (s->key.key.type != SshKey::NONE);
  const size_t kpLen = s->keyPath.length() < 127 ? (size_t)s->keyPath.length() : (size_t)127;
  memcpy(shadow.keyPath, s->keyPath.c_str(), kpLen);
  shadow.keyPath[kpLen] = '\0';
  ```

- 若 `!r.ok || !r.data.length()`：也可先调 `SshAuthKeyState probe = shadow; sshKeyPickApply(probe, r.ok, nullptr, false)` 断言返回 `SSH_PICK_UNCHANGED_CANCEL`；UI 侧直接 `s->authNotice = "已取消选择，保留原私钥"; rmSyncLabels(s); return;`。**旧代码 `s->keyPath = r.ok ? r.data : "";` 彻底删除**。
- 若 `r.ok && r.data.length()`：要求 `r.data` 以 `'/'` 开头且不以 `"/sdcard/"` 开头（files 选择器契约如此）；在栈上 `SshKey tmpKey;` + `std::string tmpAlg; std::vector<uint8_t> tmpPub;` 调 `sshKeyLoadFile(r.data, tmpKey)` 且 `sshKeyPublic(tmpKey, tmpAlg, tmpPub)`；把加载布尔传给纯函数 `sshKeyPickApply(shadow, r.ok, r.data.c_str(), loadedOk)`（它只改局部 `shadow`，成功前不动 `s`）：
  - 返回 `SSH_PICK_APPLIED`：把 `tmpKey/tmpAlg/tmpPub` 移入 `s->key`（`s->key.key = tmpKey;` 后 `tmpKey.clear()`），`s->keyPath = shadow.keyPath; s->authMethod = shadow.authMethod; rmSave(s); rmSyncLabels(s); s->authNotice = "已启用私钥认证";`。
  - 返回 `SSH_PICK_KEEP_OLD_BAD_KEY`（或路径 ≥128 非法）：`tmpKey.clear()`，`s->key`/`s->keyPath`/`s->authMethod`/NVS **一概不动**，设 `s->authNotice = "所选私钥加载失败，已保留原设置"`，`rmSyncLabels(s)`。
  - 若原私钥本就加载失败且用户第一次选了一个坏文件：保留原 `keyPath`（可能为空）与 `authMethod` 原值——若原 `authMethod==PASS` 仍保持 PASS；若用户想强制尝试新 key 但失败不会暗中改成 KEY，行为完全显式一致。

#### `rmStart` 与 `PH_CONNECTING` 连接执行

- `rmStart` 顺序：host 非空 → SSH 检查 user 非空 → **若 `mode==RM_SSH` 立即调 `sshAuthDecide`**（输入 `authMethod`、`pass.length()>0`、`keyPath.length()>0`、`keyOk`），若 `REJECT`：`s->err = authErrText(d.errCode)`（如 `"密码为空"`/`"私钥未加载或格式不支持"`），`s->phase=PH_ERR`，直接返回（不进 `PH_CONNECTING`、不发任何网络包）→ `netConnected()` 检查 → `PH_CONNECTING`。
- `PH_CONNECTING` 的 `Event::TICK` SSH 分支（运行时防御再调一次 `sshAuthDecide`）：
  - `USE_PASSWORD`：无条件只调 `s->ssh.connect(host, port, user, pass, 12000)`（即使内存里已加载私钥也不用它）。
  - `USE_KEY`：只调 `s->ssh.connectWithKey(...)`；若返回 `false`，`s->err = String("私钥认证失败: ") + s->ssh.error().c_str()`，随后走统一失败收尾（`ssh.disconnect()`、`PH_ERR`），**绝不接着调用 `s->ssh.connect`**。`static_assert(!sshAuthMayFallbackToPassword(), ...)` 与源码契约断言共同保证。
  - `REJECT`（运行时状态异常变化）：不进网络连接，直接 `s->err=authErrText(...)`、`PH_ERR`。

#### ADB 配对规则修改

- `adbPairEdit`：`s->kb.open("配对码(留空直连)", s->adbPairCode.c_str(), 16, false);`（标题不再误导为普通“可空”，最大长度 16 允许用户输入 7 位错误码并在提交时看到明确错误；第一参数为字符串字面量满足 `test_cstr_arg_guard`）。
- 键盘完成回调 `f==2`：只写 `s->adbPairCode = v;`（最多去掉首尾空白用于显示？PRD R-ADB 说键盘原样保存用户输入，所以**直接 `s->adbPairCode = String(s->kb.text())` 不 trim 不清空**；`adbPairDecide` 内部按 trim 规则判定），删除 `if (s->adbPairCode.length() < 6) s->adbPairCode = "";`。
- `adbSyncPairBtns` 第 3 项 label：空（trim 后空）→ `"配对码: 无（留空直连）"`；非空 → `"配对码: " + s->adbPairCode`（直接显示位数让用户看出少一位，不用 `******` 把少一位藏起来；配对码非长期密码，可显示）。
- `PH_ADB_PAIR` 页底部两行提示改为：`y=162` `"6位数字配对；留空直连5555"`、`y=178` `"少于/多于6位将报错不直连"`（纯 `txtCenter` 文本，无 CBox 约束）。
- `adbPairSubmit` 顺序（关键保证 INVALID 时 `adbPairWifi` 和 `connectAdb` 调用数均为 0）：
  1. host 空检查；
  2. `uint8_t pa = adbPairDecide(s->adbPairCode.c_str());`
     - `ADB_PAIR_INVALID` → `s->err = "配对码须为 6 位数字，或留空直连"; s->phase = PH_ERR; adbSyncPairBtns(s); return;`（注意 `PH_ERR` 在 `rmEvent` TAP/BACK 时现在返回 `PH_ADB_LIST`——把 `PH_ERR` 返回目标按来源改进：若是 ADB 配对错误加 `s->errFromPair` 布尔或 `s->phase` 返回 `PH_ADB_PAIR` 并**保留 `s->adbPairCode`** 供用户修改。PRD R-ADB 3 说“失败进 PH_ERR 显示配对错误并保留输入便于修改”，所以在 `PH_ERR` 恢复分支中：若 `s->mode==RM_ADB` 且 `adbPairReturnToPair` 为 true 回 `PH_ADB_PAIR`，否则回原 `PH_ADB_LIST`。新增 `bool adbPairReturnToPair=false` 成员名与按钮不冲突）。
     - `ADB_PAIR_RUN` → 先 `netConnected()` 检查（失败报 WiFi 错保留输入），提取 `char code6[7]`，`adbPairWifi(s->adbHost.c_str(), s->adbPort, code6, perr)`；失败 `s->err = perr; s->phase=PH_ERR; s->adbPairReturnToPair=true; return;`（保留 `adbPairCode`，不直连）；成功后 `s->adbPairCode=""`、`s->adbPort=5555`、`s->adbNotice="配对成功，连接 5555"`、`adbSyncPairBtns(s)`，继续走原直连 shell 流程（`adbAddDev` → `PH_CONNECTING`）。
     - `ADB_PAIR_DIRECT`（trim 后空）→ `netConnected()` 检查 → `adbAddDev` + `PH_CONNECTING` 直连 `s->adbPort`（默认 5555，用户改过端口则按当前端口连，PRD 允许）。

### 3.8 `appmgr` Activity、Intent 契约与 UI 布局

#### 注册与 Intent 枚举

`src/intent.h`（`IntentAction` 完全不动）：
```cpp
enum IntentRequest : int32_t {
  IR_NONE       = 0,
  IR_PICK_KEY   = 1,
  IR_PICK_PUSH  = 2,
  IR_PICK_FILE  = 3,
  IR_PICK_ELF   = 4,
  IR_RUN_ELF    = 5,
};
static_assert(IR_NONE == 0 && IR_PICK_KEY == 1 && IR_PICK_PUSH == 2 && IR_PICK_FILE == 3,
              "existing IntentRequest values must not change");
static_assert(IR_PICK_ELF == 4 && IR_RUN_ELF == 5 &&
              IR_PICK_ELF > IR_PICK_FILE && IR_RUN_ELF > IR_PICK_ELF,
              "IntentRequest values must be unique and appended");
```

`src/registry.cpp` 在 `elfrun` 行前或内置区域末尾加入（slot 不影响非 launcher 的 `touchcal` slot 20，因为 `launcherAt` 只遍历 `launcher==true`）：
`add({"appmgr", "应用", &appMgrApp, IC_FOLDER, 20, true, false});`（放进注释 `内置 Activity：slot 0..19...` 块之后，加注释说明 slot 20）。`appMgrApp.external=false`（初始化表不在 `App` 结构里，注册描述符 `external=false`）。

`src/apps_appmgr.cpp` 末尾初始化表（11 个字段全显式给出，最后两项回调均非空）：
```cpp
const App appMgrApp = {
  "appmgr", appMgrCreate, appMgrDestroy, nullptr, nullptr,
  appMgrDraw, appMgrEvent, 100, appMgrOnIntent, appMgrOnResult
};
```
`tickMs=100` 仅用于把“用户确认下载/拉取索引”这类耗时任务推迟到下一次 `TICK` 执行（这样按下按钮后的当前帧先画出“下载中…”提示），**`draw` 函数体内绝无网络下载或磁盘事务写调用**（源码契约测试提取 `appMgrDraw` 及仅被 draw 调用的绘制函数体断言不含 `httpsGetRaw`、`http.GET`、`storeInstallItem`、`storeImportLocal`、`SD_MMC.open`、`openWriteTrunc`）。

#### `AppMgrState`（`create` 堆分配，`destroy` 完整释放）

```cpp
enum AmView : uint8_t { AM_VIEW_LIST=0, AM_VIEW_DETAIL=1, AM_VIEW_STORE_DETAIL=2, AM_VIEW_STORE_SETTINGS=3 };
struct AppMgrState {
  uint8_t tab = 0;              // 0=已安装, 1=应用市场
  uint8_t view = AM_VIEW_LIST;
  int listSel = 0, listTop = 0;
  int storeSel = 0, storeTop = 0;
  bool confirmUninstall = false;
  bool confirmInstall = false;
  bool pendingIndexFetch = false;
  bool pendingInstall = false;
  int pendingStoreIdx = -1;
  AppPkgEntry* pkgs = nullptr;         // new(std::nothrow) AppPkgEntry[APP_PKG_MAX]，destroy delete[]
  int pkgCount = 0;
  StoreItemMeta* storeItems = nullptr; // new(std::nothrow) StoreItemMeta[STORE_INDEX_MAX_ITEMS] (~25.3KB)，destroy delete[]
  uint16_t storeCount = 0;
  char selectedFile[65] = {0};         // 详情对应文件名（按文件名定位，避免列表刷新后索引错位）
  String notice;                       // 状态/上次运行摘要/错误提示
  String storeCfgOwner, storeCfgRepo, storeCfgRef, storeCfgProxy;
  bool storeMenuOpen = false;          // 代理预设 4 选弹层（可选，直接用 store_settings 视图也可；保留预设弹层方便一键切）
  int storeMenuSel = 0;
  bool kbEditingCfg = false;
  int kbCfgField = -1;
  SoftKeyboard kb;
};
```
`AppPkgEntry[32]` ≈ 16KB 和 `StoreItemMeta[64]` ≈ 25.3KB 都在 `appMgrCreate` 用 `new (std::nothrow)` 分配到堆（带 `BOARD_HAS_PSRAM` 的 ESP32-S3 堆空间充足，避免几十 KB 局部数组压栈）；任一分配失败时释放另一个并把 `notice` 设为“内存不足”，相关功能安全禁用。`appMgrDestroy` 判空 `delete[]` 两个数组并 `delete s`。所有字段都在本实例内，零 `static`/`g_` 跨 App 共享状态（文件内部辅助常量用 `constexpr`，无跨 Activity 可写全局）。

#### 商店源 NVS（namespace `"store"`）

键名：`"owner"`, `"repo"`, `"ref"`, `"proxy"`。首次打开无键时默认 `owner=fzsz-mrjiang32`、`repo=activitized-esp32`、`ref=main`、**`proxy="https://gh-proxy.com/"`**（出厂默认 gitproxy，符合 D2）；`proxy` 为 `""` 表示 GitHub 直连。保存前调 `storeValidateOwnerRepoRef` 与 `storeBuildUrl(proxy, rawIndexUrl, ...)` 试拼验证，非法自定义前缀不保存并在 `notice` 提示原因（如“代理前缀须为 https://域名/ 且不含 raw.githubusercontent.com”）。

预设弹层 4 项（`uiActionList(c, labels, 4, storeMenuSel, 40, 24)`，内部框 y=40/64/88/112、h=22）：
1. `"直连 GitHub"` → `proxy=""`
2. `"gh-proxy（默认代理）"` → `proxy="https://gh-proxy.com/"`
3. `"ghproxy.net（备用）"` → `proxy="https://ghproxy.net/"`
4. `"自定义参数与源设置…"` → 关闭弹层进入 `AM_VIEW_STORE_SETTINGS`（4 行框：代理前缀 / owner / repo / ref + 保存按钮）

切换代理后：写 NVS、`storeCount=0`、清空旧 `storeItems`（`memset`）、`pendingIndexFetch=true`（下一次 TICK 重新拉取索引），避免切源后看到旧代理缓存索引。

#### 页面、固定坐标与事件（所有坐标满足 40×20 与 200×200 边界）

以下全部为 `constexpr int` 并在 `.cpp` 顶部 `static_assert` 验证边界；按钮均加 `COMPONENT_ASSERT_TOUCHABLE(w,h)`：

| 视图 | 元素 | 坐标/尺寸 `(x, y, w, h)` 或基线 | 行为 |
|---|---|---|---|
| 公共标签 | `uiTabs(c, names, 2, s->tab)`（`names={"已安装","市场"}`） | `UI_TAB_Y=16,H=24` | `TAP` `y<40` 且 `x<132` 切 `tab`（映射到 0 或 1），切 tab 清 `confirm*` 并回 `AM_VIEW_LIST` |
| 已安装列表 | 行框 `uiOutlined(c, 4, y, 188, 22, i==listSel)` | `y = 44 + r*24`，`r=0..4`（底最高 162） | 每行纯文字：`name`（ellipsize）+ `version` + 右侧状态短语（`可运行`/`未封装`/`元数据不全`/`元数据坏`/`预检失败`）；右侧滚动条；`TAP` 行先选中再进详情或点一次选中双击进详情（定为：单击行选中、再次点已选中行或 `CONFIRM` 进详情） |
| 已安装底部 | `导入` `(4,168,60,22)`、`全部ELF` `(68,168,64,22)`、`刷新` `(136,168,60,22)` | 底均 190，互不重叠 | `导入` → `startActivity` 选文件；`全部ELF` → `startActivity(Intent(IA_OPEN,"elfrun"),0)`；`刷新` → `appPkgRecoverTxns()` + `appPkgsScan()` |
| 详情页 | 图标 `(8,34,40,40)` 像素区；文本 x=54 宽 140（name/ver/size），下方 y=88/106/124/138 宽 188 文本 | 图标不画进小行列表只在详情画 | `c.fillRect(8,34,40,40,0)` + 合法 `hasIcon` 时 `c.drawBitmap(8,34,icon,40,40,1)`，否则 `uiIcon(c, IC_BOLT, 28, 54, 1)`；展示 author/description（换行预览）与预检状态 |
| 详情底部 | `运行` `(6,146,60,22)`、`卸载/再确认` `(72,146,60,22)`、`更新/无更新` `(138,146,56,22)`、`返回` `(6,174,188,22)` | 底 168、196，互不重叠 | 见下方行为规则 |
| 市场工具栏 | 下载源切换 `(4,58,120,20)`、`源设置` `(128,58,68,20)` | 底 78 | 第一个按钮在 `proxy==""` 与默认 `gh-proxy.com` 间一键切换并触发拉取；第二个开代理预设/自定义设置 |
| 市场列表 | 行框 `(4, y, 188, 20, sel)`，`y=84+r*22`，`r=0..3`（底最高 170） | 底部按钮 `详情/安装` `(4,176,60,22)`、`刷新商店` `(68,176,64,22)`、`代理源` `(136,176,60,22)`（底 198） | 行文字显示 `name`、`version`、大小 KB、右侧 `已装`/`可更新`/`未安装` 标记；未安装远端包不下载图标，列表纯文字（若详情画占位用 `uiIcon(c, IC_GITHUB, ...)`） |
| 市场详情确认页 | 文本区显示 `id/name/version/size/sha256前16位`、远端包 URL 摘要与“SHA-256 完整性校验，非数字签名；无 MMU 只装可信包”提示 | 按钮 `下载/再确认安装` `(6,150,92,24)`、`返回` `(102,150,92,24)`（底 174） | 第一次点下载置 `confirmInstall=true` 改 label 为 `"再确认安装"`；第二次点置 `pendingInstall=true`、`pendingStoreIdx` 与 `confirmInstall=false`、`notice="下载中..."`，返回 `true` 让主循环先画提示，下一个 `TICK` 执行 `storeInstallItem` |

按键通用规则：在列表 `KEY`/`KEY2` 上下移动选择（首尾环绕或夹紧）、`CONFIRM` 进详情/打开选中项；详情 `BACK` 消费返回列表；顶层 `AM_VIEW_LIST` 且无弹层无键盘时 `BACK` **返回 `false`**，交给 `AppManager::dispatch` 自动 `finish(IntentResult())`，绝不直接 `mgr.pop()`。软键盘打开时一律先交 `kb.handleEvent(e)`（与 `apps_remote`/`apps_files` 现有模式一致）。

#### 详情页「运行」与「更新」

- 运行：仅当当前 `entry.verified==1` 才允许（未过预检直接 `notice="ELF 预检未通过，不可运行"`）；调用**源码契约要求的字面形式**（单行写，便于测试精确匹配）：
  `bool okStart = mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgPath), IR_RUN_ELF);`
  其中 `pkgPath = String(entry.appPath)`（应用层 `/.act.data/modules/<file>.elf`）。`Intent.extra` 可带 `entry.id`（若有）供 `elfrun` 透传给 `arg`：若用 4 参构造函数带 extra，源码测试断言也要匹配，因此本设计明确写 `Intent(IA_OPEN, "elfrun", pkgPath, entry.id)` 时测试契约同时允许 3 或 4 参（本设计统一规定 **4 参 `Intent(IA_OPEN, "elfrun", pkgPath, entry.id)`**，`pkgPath` 为 `String` 局部变量）；`appmgr` 对 `elfrun` 调用写为：
  `bool okStart = mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgPath, String(entry.id)), IR_RUN_ELF);`
  为与 PRD 7.4.4 的字符串断言 `"mgr.startActivity(Intent(IA_OPEN, \"elfrun\""` 兼容，两者前缀都含该子串，测试用前缀正则匹配。若 `!okStart` 设 `s->notice = "无法打开运行页（页面栈已满或未注册）"`，**不改变自己的 view/page 状态**。
- 更新：当前详情条目 `id` 非空且商店索引已加载到同 `id` 的 `StoreItemMeta`，并且本地 `size/sha256` 或版本与远端不同 → 「更新」按钮有效，点击也走与商店下载完全相同的 `confirmInstall` → `TICK` `storeInstallItem` 流程（共用 `.part/.bak` 事务，不另写一套覆盖代码）；索引未加载时提示先切到市场标签拉取索引。

#### `appMgrOnIntent` 与 `appMgrOnResult`

- `appMgrOnIntent(void* p, const Intent& intent)`：设置页/外部 `IA_OPEN` 无 `data` 时重置为 `tab=0, view=AM_VIEW_LIST` 并刷新 `appPkgsScan`（只读扫描，绝不执行 ELF）；若 `intent.data` 是以 `/` 开头的 `.elf` 路径，可在已安装列表中找到对应条目后直接打开其详情（仍不自动执行）。
- `appMgrOnResult(void* p, const IntentResult& r)`：
  - `r.requestCode == IR_PICK_ELF`：
    - `!r.ok`：`s->notice = "已取消导入";` 不修改任何文件、不清空 `listSel` 或选中路径，直接返回。
    - `r.ok`：先验证 `r.data` 通过 `storeIsSafeAppPath(r.data.c_str(), true)`，调用纯核心 `storeImportLocal(r.data.c_str(), fs, hooks, report)`；成功（含自路径幂等）后调 `modulesScan()` 与重新 `appPkgsScan`，并把 `notice` 设为 `"已安装/已更新: "` 加 `report.message` 或包名；失败设 `notice = report.message`（例如“缺少内嵌元数据/图标，请按标准格式打包”或 `storeErrText` + 具体不符项）。
  - `r.requestCode == IR_RUN_ELF`：`if (r.data.length() > 0) s->notice = "上次运行: " + r.data; else s->notice = "未执行（已取消）";`（两种都不弹阻断错误框）；两种情况都重新跑 `appPkgsScan` 刷新已安装列表（保留当前 `selectedFile` 重新定位 `listSel`，找不到则夹紧索引）。
  - 其它 `requestCode`：忽略不崩溃。

`appMgr` 本地导入固定写为（单行满足源码契约断言）：
`bool okStart = mgr.startActivity(Intent(IA_PICK_FILE, "files", String(), ".elf"), IR_PICK_ELF);`
检查 `if (!okStart) s->notice = "无法打开文件选择（页面栈已满）";`，失败时保持当前页面状态不变。

#### `elf_runner.cpp` 收口契约

- `ElfRunnerState` 新增 `String runArg;`；`elfRunnerOnIntent` 中 `s->runArg = intent.extra;`，`doConfirmAction` 执行时：
  `elfModuleRunFile(s->path.c_str(), s->runArg.length() ? s->runArg.c_str() : nullptr, (uint32_t)s->runArg.length(), s->summary);`
  （`arg_len` 是 `uint32_t`，与 `module_elf.h` 签名一致。）
- 新增内部辅助 `finishExecuted(ElfRunnerState* s)`：
  ```cpp
  String data = s->summary.message;
  if (data.length() == 0) data = "已执行（无摘要）";
  mgr.finish(IntentResult(0, s->summary.ok, data));
  ```
  `ELP_RESULT` 的 BACK 与 TAP/CONFIRM 都改调 `finishExecuted(s)`。
- 其余返回路径不变：从列表进详情（`from_list=true`）BACK 回列表；从 `appmgr` 或 `files` 直接带路径进详情（`from_list=false`）BACK 返回 `false` → `AppManager::dispatch` 自动 `finish(IntentResult())`（`ok=false, data=""`），**用户未执行直接取消时 `data` 必为空**；列表顶层 BACK 也走默认 `finish(IntentResult())`。结果页在 `finish` 前内部不提前 pop 子页面，保证一次 `finish` 只弹一层并把栈上保存的 `IR_RUN_ELF=5` 回填进 `r.requestCode` 回调 `appmgr.onResult`。
- `apps_files.cpp` 从文件管理点 `.elf` 走 `Intent(IA_OPEN, "elfrun", full)` 默认 `requestCode=0`，`finish` 回到 `files` 时若 `files.onResult` 为空 `manager.cpp:45` 自动跳过，无副作用，因此**无需改 `apps_files.cpp`**。
- `appmgr` 打开兼容裸 ELF 或任意已安装 `.elf` 都经上述 `IR_RUN_ELF` 链路，`elfrun` 自己负责详情页两次点击确认（`confirm_armed` 两步），`appmgr` 绝不在本地直接执行。

---

## 3.9 类与接口关系图（Mermaid `classDiagram`）

> 说明：C++ 构造函数即模板要求的实例初始化（等价 `__init__`）；纯策略模块无状态，用 `<<namespace>>` 标注其自由函数接口，不为了画图硬造单例。关系箭头标明组合/依赖方向。

```mermaid
classDiagram
  class App {
    +const char* name
    +void* create()
    +void destroy(void*)
    +void draw(void*, Canvas&)
    +bool event(void*, const Event&)
    +uint16_t tickMs
    +void onIntent(void*, const Intent&)
    +void onResult(void*, const IntentResult&)
  }
  class AppManager {
    +bool startActivity(const Intent&, int32_t requestCode)
    +bool finish(const IntentResult&)
    +bool dispatch(const Event&)
    +int depth()
  }
  class Intent {
    +IntentAction action
    +const char* target
    +String data
    +String extra
    +bool valid()
  }
  class IntentResult {
    +int32_t requestCode
    +bool ok
    +String data
  }
  class AppRegistry {
    +static void init()
    +static const App* find(const char*)
    +static int launcherCount()
  }
  class appMgrAppSpec {
    +AppMgrState state
    +void appMgrOnIntent(void*, const Intent&)
    +void appMgrOnResult(void*, const IntentResult&)
  }
  class AppMgrState {
    +AppPkgEntry* pkgs
    +StoreItemMeta* storeItems
    +uint8_t tab
    +uint8_t view
    +String notice
    +void __init__()
    +void refreshInstalled()
    +void runPendingStoreJob()
  }
  class RemoteState {
    +uint8_t authMethod
    +String pass
    +String keyPath
    +KeyHolder key
    +String adbPairCode
    +bool authMenuOpen
  }
  class AuthPolicyPure {
    +sshAuthDecide(AuthInput) AuthDecision
    +adbPairDecide(char*) uint8_t
    +sshKeyPickApply(SshAuthKeyState&, bool, const char*, bool) SshKeyPickStatus
    +sshAuthMigrateMethod(uint8_t, bool) uint8_t
  }
  class ActMetaPure {
    +actMetaParseReader(ActByteReader, ActPkgMeta&, uint8_t*, uint32_t&, ActMetaErr&) ActMetaStatus
    +actMetaParse(uint8_t*, size_t, ActPkgMeta&, uint8_t*, uint32_t&, ActMetaErr&) ActMetaStatus
    +actMetaIdValid(char*) bool
  }
  class ActPkgMeta {
    +char id[33]
    +char name[65]
    +char version[33]
    +char author[65]
    +char description[257]
  }
  class ActByteReader {
    +void* ctx
    +uint32_t size
    +readAt(void*, uint32_t, uint8_t*, uint32_t) bool
  }
  class PkgFs {
    +void* ctx
    +ready(void*) bool
    +size(void*, const char*) int64_t
    +openWriteTrunc(void*, const char*) PkgFd
    +read(void*, PkgFd, uint8_t*, uint32_t) int32_t
    +write(void*, PkgFd, const uint8_t*, uint32_t) int32_t
    +rename(void*, const char*, const char*) bool
    +remove(void*, const char*) bool
  }
  class StoreDownloader {
    +void* ctx
    +get(void*, const char*, uint32_t, uint32_t, StoreByteSink*) StoreDownloadResult
  }
  class StoreInspectHooks {
    +void* ctx
    +elfPrecheck(void*, const char*) bool
    +readMeta(void*, const char*, ActPkgMeta&, uint8_t*, ActMetaErr&) ActMetaStatus
  }
  class StoreProtoPure {
    +storeBuildUrl(char*, char*, char*, size_t) bool
    +storeBuildRawPkgUrl(char*, char*, char*, char*, char*, size_t) bool
    +storeIndexParse(uint8_t*, size_t, StoreItemMeta*, uint16_t, uint16_t&, StoreErr&) bool
    +storeInstallItem(StoreItemMeta&, char*, PkgFs&, StoreDownloader&, StoreInspectHooks&, StoreInstallReport&) bool
    +storeImportLocal(char*, PkgFs&, StoreInspectHooks&, StoreInstallReport&) bool
    +storeCommitPart(PkgFs&, const char*, StoreInstallReport&) bool
  }
  class StoreNetAdapter {
    +StoreNetAdapter()
    +storeFetchIndexHttps(char*, StoreItemMeta*, uint16_t, uint16_t&, char*, size_t) StoreErr
    +makeSdPkgFs() PkgFs
    +makeHttpsStoreDownloader() StoreDownloader
  }
  class ModuleElfAdapter {
    +appPkgsScan(AppPkgEntry*, int) int
    +appPkgReadEmbedded(char*, ActPkgMeta&, uint8_t*, uint32_t&, ActMetaErr&) ActMetaStatus
    +elfModuleInspectFile(char*, uint32_t*, String&) bool
    +elfModuleRunFile(char*, const char*, uint32_t, ElfModuleRunSummary&) bool
  }
  class ElfRunnerActivity {
    +ElfRunnerState st
    +elfRunnerOnIntent(void*, const Intent&)
    +finishExecuted(ElfRunnerState*)
  }

  AppManager o-- App : 栈深<=6 持有指针
  AppRegistry --> App : find/launcherAt 返回
  AppManager ..> Intent : startActivity
  AppManager ..> IntentResult : finish 回填 requestCode
  AppRegistry --> appMgrAppSpec : 仅注册宿主 appmgr(slot 20)
  appMgrAppSpec *-- AppMgrState : create new / destroy delete
  appMgrAppSpec ..> StoreProtoPure : 调事务核心不碰 HTTP 细节
  appMgrAppSpec --> StoreNetAdapter : 使用固件 PkgFs/Downloader
  appMgrAppSpec --> ModuleElfAdapter : appPkgsScan 与只读预检
  AppManager --> ElfRunnerActivity : target="elfrun" IR_RUN_ELF
  ElfRunnerActivity --> ModuleElfAdapter : 仅 elf_runner 调 elfModuleRunFile
  RemoteState --> AuthPolicyPure : rmStart/PH_CONNECTING/adbPairSubmit 调用
  appMgrAppSpec ..> ActMetaPure : 详情/导入经 module_elf 间接使用
  ModuleElfAdapter --> ActMetaPure : 薄 readAt 包装喂纯解析器
  StoreProtoPure --> ActMetaPure : id 校验/复用 actjson
  StoreProtoPure --> PkgFs : 组合接口表 ctx+函数指针
  StoreProtoPure --> StoreDownloader : 注入下载 get
  StoreProtoPure --> StoreInspectHooks : 注入预检与 meta 读取
  StoreProtoPure ..> ActPkgMeta : 安装一致性核对
  ActMetaPure --> ActByteReader : readAt 分片读取
  ActMetaPure ..> ActPkgMeta : 校验全过才 memcpy 输出
```

---

## 4. Program Call Flow（Mermaid `sequenceDiagram`）

### 4.1 启动注册、进入 `appmgr` 与列表初始化

```mermaid
sequenceDiagram
  participant Main as main.cpp
  participant Reg as AppRegistry
  participant AM as AppManager
  participant AMgr as appmgr (appMgrApp)
  participant ME as module_elf (appPkgsScan)
  participant ELF as elfModuleInspectFile
  participant Meta as act_meta (appPkgReadEmbedded)

  Main->>Reg: AppRegistry::init()
  Reg->>Reg: 原有 26 项 + appmgr(slot 20, launcher=true, IC_FOLDER) = 27 项
  Main->>ME: modulesScan() (原 16 槽 .bin+.elf 兼容保留)
  Note over Main,ME: Launcher 3x3 动态分页：21 个 launcher=true -> 3 页(9/9/3)
  Main->>AM: Launcher 点击/TAP 后 mgr.startActivity(Intent(IA_OPEN,"appmgr"))
  AM->>Reg: find("appmgr")
  AM->>AMgr: push -> appMgrCreate() (new AppMgrState + 两个堆数组)
  AMgr->>AMgr: NVS 读 store 配置(默认 proxy=https://gh-proxy.com/)
  AMgr->>AMgr: appPkgRecoverTxns() 恢复孤儿 .part/.bak
  AMgr->>ME: appPkgsScan(pkgs, APP_PKG_MAX=32)
  loop 每个 .elf (忽略 .part/.bak)
    ME->>ELF: 只读预检(不分配执行内存/不运行)
    ME->>Meta: readAt 只读头表与两节
    Meta-->>ME: ActMetaStatus + 定长 ActPkgMeta/icon
    ME->>ME: 映射为 READY/UNPACKED/PARTIAL/BAD_META/ELF_BAD
  end
  ME-->>AMgr: pkgCount
  AMgr->>AM: appMgrOnIntent(st, intent) -> 列表态
  AM->>AMgr: appMgrDraw(c) (纯绘制)
```

### 4.2 本地 SD 导入、原子提交与取消回传

```mermaid
sequenceDiagram
  participant U as 用户
  participant AMgr as appmgr
  participant AM as AppManager
  participant Files as files Activity
  participant Core as store_proto (storeImportLocal)
  participant FS as PkgFs (SD POSIX 适配)
  participant ME as module_elf

  U->>AMgr: 点「导入」(4,168,60,22)
  AMgr->>AM: startActivity(Intent(IA_PICK_FILE,"files",String(),".elf"), IR_PICK_ELF=4)
  AM->>AM: 检查 _n<6 且 find("files") 非空, 保存 requestCode=4
  AM->>Files: push + filesOnIntent -> pickMode=3, s_pickFilter=".elf"
  alt 用户取消(BACK 或取消行)
    Files->>AM: mgr.finish(IntentResult(0,false))
    AM->>AM: pop 并回填 r.requestCode = 4
    AM->>AMgr: appMgrOnResult(st, r)
    AMgr->>AMgr: notice="已取消导入", 不改 keyPath/选中项/文件
  else 用户选中 .elf 文件
    Files->>AM: mgr.finish(IntentResult(0,true,"/ext/pkg.elf"))
    Note over AM,Files: r.data 为应用层路径，不带 /sdcard
    AM->>AMgr: onResult requestCode==4, ok=true, data="/ext/pkg.elf"
    AMgr->>Core: storeImportLocal("/ext/pkg.elf", fs, hooks, report)
    Core->>FS: ready/size/预检 hooks 对源只读校验
    Core->>Core: 要求 ACT_META_OK 且 elfPrecheck=true
    alt 源路径 == 规范目标 ACT_MODULE_DIR+id+".elf"
      Core-->>AMgr: 成功幂等(不创建 .part)
    else 正常导入
      Core->>FS: 分块 1024B 写 <id>.elf.part 并 close
      Core->>FS: 核对 part 大小 + SHA/元数据/预检复检
      Core->>FS: target 存在则 rename(target,bak)，再 rename(part,target)
      Core-->>AMgr: report(STORE_OK, NEW/UPDATED)
      AMgr->>ME: modulesScan() + appPkgsScan() 刷新
    end
    Note over Core,FS: 任一步失败走统一 fail：close 句柄、删 part、必要时 bak 回滚 target
  end
```

### 4.3 商店索引拉取、URL 拼接与包下载事务/故障回滚

```mermaid
sequenceDiagram
  participant U as 用户
  participant AMgr as appmgr UI/event(TICK)
  participant SP as store_proto
  participant SN as store_net (HTTPS 适配)
  participant Net as GitHub raw 或 gitproxy
  participant FS as PkgFs (VFS)

  U->>AMgr: 切到「市场」标签 / 刷新商店
  AMgr->>SP: storeBuildRawIndexUrl(owner,repo,ref)
  AMgr->>SP: storeBuildUrl(proxyPrefix, rawIndexUrl)
  Note over AMgr,SP: proxy="" -> 直连；gh-proxy.com -> 前缀+完整 https://raw...；幂等
  alt URL 拼出失败(非 https/含 .. /坏前缀)
    SP-->>AMgr: false -> notice 报错，不发网络请求
  else pendingIndexFetch 在下一 TICK 执行
    AMgr->>SN: storeFetchIndexHttps(finalUrl, storeItems, 64, ...)
    SN->>Net: httpsGetRaw (<=48KB 上限, timeout=15s)
    Net-->>SN: HTTP 200 + JSON body
    SN->>SP: storeIndexParse(body, len, ...) (上限 32KB, 64 项, 拒重复 id)
    SP-->>AMgr: storeCount + StoreItemMeta[]
  end
  U->>AMgr: 市场详情页两次确认下载安装
  AMgr->>AMgr: 先画 "下载中..."，下一 TICK 执行 (draw 内不联网)
  AMgr->>SP: storeInstallItem(item, finalPkgUrl, fs, dl, hooks, report)
  SP->>FS: fs.ready() 与 ensureDir (未就绪直接失败，0 次下载)
  SP->>SP: 若本地 size+sha256 已一致且 meta 合法 -> STORE_INST_SAME 直接返回
  SP->>FS: openWriteTrunc(<id>.elf.part)
  SP->>SN: dl.get(finalPkgUrl, max=512KB, timeout=20s, sink=写 .part)
  SN->>Net: HTTPClient GET (最多 3 跳，拒绝 http:// 与 // 重定向)
  Net-->>SN: 200 流式字节块
  SN->>SP: sink.write 分块写入 .part (累计 receivedBytes)
  SP->>FS: close(part)
  SP->>FS: 核对 size == item.size (不符 STORE_ERR_SIZE_MISMATCH)
  SP->>FS: 重读 part 分块算 ssh::Sha256 与 item.sha256 比较
  SP->>SP: hooks.elfPrecheck(part) + readMeta==ACT_META_OK + id/version/name 一致
  alt 全部通过
    SP->>FS: 有旧 target 先 rename(target,bak) 再 rename(part,target)，成功删 bak
    SP-->>AMgr: report ok, kind=NEW/UPDATED
    AMgr->>AMgr: modulesScan() + 刷新列表，notice="安装成功"
  else 任一失败(404/超时/大小/sha/坏 meta/id 不符)
    SP->>FS: close(若仍开) + remove(part) + 如已动 bak 则 rename(bak,target) 回滚
    SP-->>AMgr: report.err 对应 StoreErr
    AMgr->>AMgr: notice=具体原因；断言目录 0 个 .part、0 个 .bak、旧 target 哈希不变
  end
```

### 4.4 经 `elfrun` 二次确认运行与标准 `onResult` 闭环

```mermaid
sequenceDiagram
  participant U as 用户
  participant AMgr as appmgr
  participant AM as AppManager
  participant Run as elfrun (elf_runner)
  participant ME as module_elf

  U->>AMgr: 详情页点「运行」
  alt entry.verified == 0
    AMgr->>AMgr: notice="ELF 预检未通过，不可运行"(不跳转)
  else 预检通过
    AMgr->>AM: startActivity(Intent(IA_OPEN,"elfrun",pkgPath,id), IR_RUN_ELF=5)
    alt 栈满(_n>=6)或未注册 -> 返回 false
      AM-->>AMgr: false
      AMgr->>AMgr: notice="无法打开运行页(页面栈已满)"，页面状态不变
    else 成功
      AM->>Run: push + elfRunnerOnIntent(data=pkgPath, extra=id)
      Run->>ME: elfModuleInspectFile 只读预检
      Run->>Run: page=ELP_DETAIL, from_list=false, confirm_armed=false
      alt 用户未执行按 BACK
        U->>Run: BACK
        Run-->>AM: event 返回 false(未消费)
        AM->>AM: dispatch 自动 finish(IntentResult())，回填 requestCode=5
        AM->>AMgr: onResult(rc=5, ok=false, data="")
        AMgr->>AMgr: notice="未执行（已取消）" + 刷新列表
      else 用户两次确认执行
        U->>Run: 确认 -> doConfirmAction -> elfModuleRunFile(arg=runArg)
        Run->>ME: 映射内部 RAM -> act_module_entry -> elfUnload
        Run->>Run: page=ELP_RESULT (展示成功或失败摘要)
        U->>Run: BACK / TAP / CONFIRM 离开结果页
        Run->>AM: finishExecuted -> mgr.finish(IntentResult(0, summary.ok, 非空摘要 data))
        AM->>AM: pop 并覆盖 r.requestCode=5，回调栈顶 appmgr.onResult
        AM->>AMgr: onResult(rc=5, ok, data=执行摘要)
        AMgr->>AMgr: notice="上次运行: "+r.data + appPkgsScan 刷新
      end
    end
  end
```

### 4.5 SSH 选钥/取消/显式连接与 ADB 配对决策

```mermaid
sequenceDiagram
  participant U as 用户
  participant UI as apps_remote UI/event
  participant Pol as auth_policy 纯函数
  participant Key as ssh_key 加载器
  participant NVS as Preferences("remote")
  participant SSH as ssh::Client

  U->>UI: 点击第5行「认证」
  UI->>UI: authMenuOpen=true (画 uiActionList 3 项)
  alt 选「使用密码登录」
    UI->>UI: authMethod=PASS, 保留已加载私钥备用, rmSave, rmSyncLabels
  else 选「选择 SD 私钥」
    UI->>UI: startActivity(IA_PICK_KEY, IR_PICK_KEY)
    alt 用户取消 (r.ok=false)
      UI->>UI: rmOnResult 早退：keyPath/authMethod/key/pass 全不变，notice 提示保留
    else 选中文件 r.ok=true
      UI->>Key: 先加载到临时 SshKey tmpKey + sshKeyPublic(tmp)
      alt 加载或公钥提取失败
        UI->>UI: tmpKey.clear()；sshKeyPickApply 返回 KEEP_OLD_BAD_KEY；原 key/authMethod 不变
      else 成功
        UI->>UI: 替换 s->key，keyPath=r.data，authMethod=KEY，rmSave，label 标「认证: 私钥 <名>」
      end
    end
  else 选「清除已选私钥」两次确认
    UI->>Pol: sshAuthClearKey -> method=PASS, keyPath 清, keyLoaded=false
    UI->>UI: s->key.clear(), keyPath="", rmSave(NVS key="", authMethod=0), authMethod=PASS
  end
  U->>UI: 点「连接」(rmStart)
  UI->>Pol: sshAuthDecide({authMethod, hasPass, hasKeyPath, keyOk})
  alt REJECT
    Pol-->>UI: action=REJECT, errCode -> "密码为空"/"私钥未加载或格式不支持"
    UI->>UI: s->err=文案, phase=PH_ERR (不进入 PH_CONNECTING)
  else USE_PASSWORD
    UI->>SSH: PH_CONNECTING 中只调 ssh.connect(..., pass) (不受残留私钥影响)
  else USE_KEY
    UI->>SSH: PH_CONNECTING 中只调 ssh.connectWithKey(...)
    alt 服务器拒绝公钥返回 false
      UI->>UI: err="私钥认证失败: "+原因, disconnect, PH_ERR (密码 connect 调用 0 次)
    end
  end
  Note over U,UI: ADB: adbPairSubmit 先调 adbPairDecide(code) -> INVALID 时 adbPairWifi=0 次且 connectAdb=0 次，保留输入进 PH_ERR；DIRECT 只直连；RUN 先配对成功再清码走 5555
```

---

## 5. Anything UNCLEAR（未决点、假设与定案取舍）

以下均按 PRD “定案执行、不反问用户”原则直接定案，工程师无需再来回确认：

1. **NVS `authMethod` 键名差异**：简报条目写 `authm`，PRD 正文 1.3 第 48 行明确写 `"authMethod"`。本设计采用 **`"authMethod"`**（符合 NVS 15 字节键长限制且语义自解释）；若主理人坚持短键名，只需把 `apps_remote.cpp` 的两处字符串字面量与契约测试同步替换，纯函数和测试逻辑完全不受影响。
2. **`version` 字段缓冲长度**：简报示例写 `version[25]`，但 PRD 3.3 表格规定 `version` 字节长度 `1..32`，因此缓冲必须为 `char version[33]`（`StoreItemMeta.version` 同为 `[33]`），以 PRD 字段规则为准。
3. **索引里的未知 `url`/`path` 字段**：采取 PRD 7.3 D 的“未知字段语法合法则忽略”，但出于安全**永不读取或使用**它们，包 URL 永远由客户端按 `<id>.elf` 固定规则构造。这样既向后兼容又实现 PRD “索引无法让客户端请求任意第三方 URL”的安全目标。
4. **FATFS 双故障极端边界**：本设计保证任意**单个故障点**（写中途失败、备份 rename 失败、提交 rename 失败、下载/大小/哈希/元数据任一失败）注入后旧包哈希不变且 0 `.part`/0 `.bak` 残留。若提交失败后用于回滚的 `rename(bak,target)` 本身也因 SD 卡物理掉电/硬件故障失败，软件无法凭空恢复字节，此时保留 `.bak` 并报 `STORE_ERR_ROLLBACK`，下次启动 `appPkgRecoverTxns` 在正式文件不存在且 `.bak` 存在时自动把 `.bak` 恢复回 `.elf`。这是 FATFS 无日志文件系统下诚实的物理边界。
5. **TLS 证书校验**：现有 `httpsGetRaw`（`httpcache.cpp:226`）与 `audio.cpp` 均 `setInsecure()`，本固件商店下载沿用同一 TLS 配置（否则未同步 RTC 时全数握手失败），README 必须如实写明“HTTPS 加密与跳转白名单 + SHA-256 完整性，不等于证书链强校验，也不等于商店签名”。商店 Ed25519 数字签名列 P1。
6. **同步下载期间界面阻塞**：下载在 `TICK` 中同步执行（不在 `draw`），期间主循环不能响应触摸/返回；包总超时预算严格 ≤20s（跨重定向共享同一 `t0` 截止时间），下载循环内 `yield()/delay(1)` 防看门狗（仓库 `main.cpp` 已 `disableLoopWDT`）。索引 `httpsGetRaw` 的 `timeoutMs` 在现有实现里是按跳设置，极端多跳时理论阻塞可能超过 15s，属现有函数行为，文档与 README 不夸大为“硬 15s 必返回”。
7. **真机与第三方代理未测边界**：本设计阶段只实测了 objcopy/x86 编译/ASan；仓库 PRD 记录了编写环境 curl 访问 `gh-proxy.com` 与 `ghproxy.net` 拼接 URL 返回 200、直连 200，以及 `ghfast.top` 连接失败。本轮自动化测试**不依赖真实外网**，不拿真机 WiFi/TLS 未测冒充已验证；第三方代理随时可能失效或缓存旧索引，UI 提供一键切直连/备用源，`ref` 支持 commit SHA（`[A-Za-z0-9._/-]` 且禁 `..`）绕 CDN 旧缓存。
8. **信任上限与无 MMU**：`index.json` 与包来自同一源，SHA-256 能抓传输截断、单包被换、CDN 索引/包缓存不同步，**不能防攻击者同时替换索引和包**；ESP32-S3 无 MMU，注入内部可执行 RAM 的代码拥有与固件相同权限，必须保留用户确认与“只装可信源”提示，绝不在扫描/列表/`onIntent` 自动执行。
9. **`elfrun` 旧列表与独立扫描的关系**：`elfrun` 列表若继续用 `modulesScan()` 在 16 个 `.bin` 占满槽位时仍会少列 `.elf`；本轮保持 `ACT_MODULE_MAX=16` 和 `modulesScan()` 不变，`appmgr` 列表用独立 32 槽 `appPkgsScan`，从 `appmgr` 点运行传的是直接文件路径进 `elfrun` 详情，**不受混扫漏项影响**。为让旧入口也更稳，`elfrun` 列表数据源可在 T4 顺手改为调用 `appPkgsScan`（只取 `appPath/verified`），若工程师想最小改动也可保留旧 `collectElfIndices`，两种都满足 PRD（因为 PRD 只强制 `appmgr` 不依赖混扫），测试不对此强加额外约束。

---

# Part B: Task Decomposition

## 6. Required Packages

不新增任何 C++ 或 Python 第三方库依赖：

```text
- adafruit/Adafruit GFX Library@^1.11.11 : 既有 UI 图形库（Canvas 继承 Adafruit_GFX，提供 drawBitmap；platformio.ini 已声明，保持不变）
- PlatformIO Core 6.x（环境工具，非 lib_deps；本机命令 python3 -m platformio run -e esp32s3）
- xtensa-esp32s3-elf / xtensa-esp-elf GCC 工具链（环境工具：gcc/g++/strip/objcopy/readelf/nm/objdump；需含 objcopy）
- qemu-xtensa（环境工具，linux-user 模拟；复用 tests/elf/toolchain.py 探测）
- 宿主机 g++（C++17，支持 -fsanitize=address,undefined；已实测可用）
- Python 3 标准库（json/hashlib/struct/tempfile/shutil/subprocess/re/ast/os/pathlib 等；build_store.py 与 compliance.py 禁止引入第三方依赖，不引 ArduinoJson、不引 pyelftools）
```

## 7. Task List（按依赖排序，共 5 个任务，硬上限内）

每个任务负责 ≥3 个文件；测试文件按 2.2 节唯一归属，两个任务绝不共同编辑同一个测试文件（唯一例外约定：`tests/run_all.py` 只归 T5 改，`tests/test_intent.py` 只归 T4 追加）。T2、T3 互相独立，T4 只需消费 T2 已定接口头文件（接口签名已在本文固定，编码可按接口契约并行，编译联调在依赖任务完成后进行）。

### T1 — 项目基础设施与全局 Intent/注册契约锁定（P0）

- **Task ID**：`T1`
- **Dependencies**：`[]`（无前置）
- **Source Files**（配置文件 + Activity 入口声明/注册 + 依赖常量声明集中在一个任务）：
  - `platformio.ini`（配置与依赖声明注释；不分散到其他任务）
  - `src/intent.h`
  - `src/elf_format.h`
  - `src/apps.h`（`appMgrApp` Activity 入口声明）
  - `src/registry.cpp`（`appmgr` Activity 注册入口）
- **实现要点**：
  1. `platformio.ini` 保持 `adafruit/Adafruit GFX Library@^1.11.11` 与 `-std=gnu++17` 不变，在 `build_flags` 注释块说明可用 `-DSTORE_GH_OWNER/-DSTORE_GH_REPO/-DSTORE_GH_REF` 覆盖仓库源默认（字符串宏默认放在 `store_proto.h` 的 `#ifndef` 兜底，避免 ini 引号转义问题，此处只写注释不改生效 flags）。
  2. `src/intent.h`：`IntentRequest` 末尾追加 `IR_PICK_ELF=4`、`IR_RUN_ELF=5`；`IntentAction` 一项不加；加 3.8 节的两个 `static_assert`。
  3. `src/elf_format.h`：在 `namespace actelf::wire` 增加 `SHT_PROGBITS=1`、`SHT_STRTAB=3`、`SHF_ALLOC=0x2`，加 `static_assert(SHT_PROGBITS == 1 && SHF_ALLOC == 0x2 && sizeof(ShdrDisk) == 40, ...)`。
  4. `src/apps.h` 末尾（其他 `extern` 一起）加 `extern const App appMgrApp;`；`src/registry.cpp` `init()` 内加 `add({"appmgr", "应用", &appMgrApp, IC_FOLDER, 20, true, false});`。
  5. 注意：本任务完成后到 T4 创建 `apps_appmgr.cpp` 前，单独全量固件链接会缺 `appMgrApp` 定义，这是正常的分任务中间态；T1 验收以头文件编译断言检查与注册表源码检查为主，完整链接在 T4 后做。
- **验收标准 / 对应测试**：
  - `python3 tests/test_intent.py`、`python3 tests/test_static.py` 中原有断言（注册表 `&appMgrApp` 在 T4 前若跑解耦测试会因缺实现文件 `src("apps_appmgr.cpp")`？注意：`test_registry_and_launcher_decoupled` 只检查 `apps.h` 每个 extern 在 `registry.cpp` 有 `&X` 和 launcher 文件无硬编码指针，**不要求读 `apps_appmgr.cpp` 文件内容**，因此 T1 改完 `apps.h` 与 `registry.cpp` 后 `test_intent.py` 立即可绿！只有 T4 自己的源码契约测试在 T4 后跑）。
  - Xtensa `-fsyntax-only` 编译包含 `intent.h` 的小检查单元（用 compiledb include flags）断言 `IR_PICK_ELF==4 && IR_RUN_ELF==5` 通过。

### T2 — 纯逻辑核心、ELF 元数据/独立扫描与远端认证收口（P0）

- **Task ID**：`T2`
- **Dependencies**：`[T1]`（使用 `elf_format.h` 新常量）
- **Source Files**：
  - `src/auth_policy.h`、`src/auth_policy.cpp`
  - `src/act_meta.h`、`src/act_meta.cpp`（含导出的纯 `actjson` 解析器）
  - `src/store_proto.h`、`src/store_proto.cpp`（URL/index/SHA + `PkgFs`/事务/恢复/卸载核心）
  - `src/module_elf.h`、`src/module_elf.cpp`（`AppPkgEntry`、`appPkgsScan`、`appPkgReadEmbedded`、`appPkgRecoverTxns`）
  - `src/apps_remote.cpp`（认证与 ADB 全部改造）
  - `tests/native/core_unit_main.cpp`（本任务独占）
  - `tests/test_ext_unit.py`（本任务独占）
- **实现要点**：
  1. 严格按 3.2~3.4 的签名实现纯核心，头文件/源文件只含 `<stdint.h>/<stddef.h>/<string.h>` 及 `icons.h`/`act_module_api.h`/`ssh_crypto.h`（`store_proto.cpp` 引 `ssh_crypto.h` 用 `ssh::Sha256`），零 `String`、零 `Arduino.h`、零 `malloc/new`。`store_proto` 的 `elfPrecheck` 通过 `StoreInspectHooks` 注入，因此纯核心连 `elf_loader` 链接依赖都不强制（测试可注入真 `elfInspect`）。
  2. `act_meta` 全前缀边界安全、重复键/UTF-8 代理对/整数词法/所有字段白名单与长度规则按 3.3；`store_proto` 的 `storeCommitPart` 与 `storeInstallItem`/`storeImportLocal` 所有失败分支统一走 `failCleanup`，禁止裸 `return false;` 留 `.part`（配合 AP-10 源码规则）。所有字符串拼接/复制用有界辅助函数（本核心禁用 `strlen`/`strstr`，自定义 `boundedLen`）。
  3. `apps_remote.cpp` 按 3.7 落地并保留所有旧测试字面量与布局公式。新增 `RemoteState` 成员逐个写类型与名字（`authMethod`、`authMenuOpen`、`authMenuSel`、`confirmClearKey`、`adbPairReturnToPair`、`authNotice`），不与任何 `Button*` 同名。T2 阶段保持 `remoteApp` 初始化表第 10 项为 `nullptr`、第 11 项 `rmOnResult` 不变。
  4. `core_unit_main.cpp`：
     - 自包含轻量 `CHECK(cond)` 宏，失败打印用例名与行号并累加 `failures`；纯测试套件拆成 `runAuthMatrix(...)`、`runPairMatrix(...)`、`runMetaSuite(...)`、`runIndexUrlSuite(...)`、`runShaSuite(...)`、`runMemVfsTxnSuite(...)` 等函数；认证矩阵函数接受函数指针 `AuthDecideFn` 与 `PickFn` 等策略参数，正常跑传生产函数，`--mutant` 模式传本文件内定义的坏策略 mutant（`badAuthDecide`：key 不可用回退 PASS；`badPickApply`：取消清空 keyPath；`badPairDecide`：5 位码归 DIRECT；外加 C++ 层 commit 坏策略/事务包装 mutant）跑**同一套断言函数**，要求每个 mutant 的 `failures > 0`（全部被抓住才打印 `ALL_MUTANTS_CAUGHT` 并退出 0）。
     - 含固定容量内存 `PkgFs`（如最多 16 文件、单文件 16KB 固定数组，BSS 分配），支持按“第 N 次 write 失败 / 第 N 次 rename 失败（指定 part→target 那次）/ close 失败 / size 不符”注入；所有用例结束检查 `.part/.bak` 计数为 0、旧文件哈希不变。
     - x86 分支 `int main(int argc,char** argv)` 支持无参正常跑与 `--mutant`；Xtensa 分支定义 `extern "C" int harness_main(int argc, const char** argv)`，同时提供 freestanding `memcpy/memset/memmove/memcmp/strlen/strcmp`（若链接器报缺其它符号按 nm 输出补齐纯循环实现），用 `act_sys_write` 输出计数标记，用 `act_sys_exit(failures ? 1 : 0)` 退出。
  5. `test_ext_unit.py`：
     - x86 命令：`g++ -std=c++17 -Wall -Wextra -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -Iinclude -Isrc` 编译 `src/auth_policy.cpp src/act_meta.cpp src/store_proto.cpp src/ssh_crypto.cpp tests/native/core_unit_main.cpp -o tests/out/native_ext_unit`（测试 `main` 中 `PkgFs` 的内存/文件钩子直接调生产 `elfInspect` 时再加 `src/elf_loader.cpp -Iinclude`）。先跑无参（断言 rc=0、stdout 含 `CASES_PASSED >= <下限>`），再跑 `--mutant`（断言 rc=0 且每个命名 mutant 都打印 `MUTANT_CAUGHT <name>`）。解析器全前缀截断与 ≥2000 次固定种子变异都在 x86 此进程内跑（Sanitizer 下零越界零 UB）。
     - Xtensa 复跑：复用 `tests/elf/toolchain.py` 的 `find_toolchain()`、`harness_cflags()`、`harness_ldflags()`、`find_qemu()`，编译 `src/auth_policy.cpp src/act_meta.cpp src/store_proto.cpp src/ssh_crypto.cpp tests/native/core_unit_main.cpp tests/elf/xtensa_runtime.S -o .pio/ext-tests/core_unit_qemu -lgcc`（`-Iinclude -Isrc`）；运行 `nm -u` 断言无未定义符号、`objdump -d` 断言无 `muluh`；`subprocess.run([qemu, bin], timeout=60)` 断言退出码 0 且 stdout 含通过标记。**工具链/QEMU 缺失抛 `RuntimeError` 非零退出，不 skip**。
- **验收标准 / 对应测试**：
  - 独立运行：`python3 tests/test_ext_unit.py` → rc=0。
  - SSH 认证与私钥选择/迁移矩阵 ≥12 例（实际穷举布尔组合 2×2×2×2=16 组合 × 合法 method 2 种 + 非法 method 边界全跑）、ADB ≥8 例；`KEY`+坏私钥严格 `REJECT` 且非 `USE_PASSWORD`。
  - meta ≥30 正/负例（含重复节、`SHF_ALLOC`、`sh_addr!=0`、进 `PT_LOAD`、shstr 无 NUL、重复 JSON 键、代理对/BOM/原始 NUL/坏 UTF-8/控制字符/entry/abi/icon 值）；ELF 缓冲区**每个字节长度全前缀截断** + ≥2000 次种子变异在 ASan/UBSan 下零崩溃；只有返回 `ACT_META_OK` 时字段才非默认合法值。
  - 索引 ≥12 例、URL/路径 ≥15 例（含 `https://gh-proxy.com///` 归一、幂等、`http://` 代理拒绝、代理含 `raw.githubusercontent.com` 拒绝、含 `..`/`?`/`#`/`@` 的 owner/repo/ref/id 拒绝）；SHA-256 FIPS 向量（含百万 `'a'` 分块 update）100% 一致。
  - `python3 tests/test_static.py` 与 `python3 tests/test_intent.py` 原有断言全过（`uiTabs(c, modes, 3, (int)mode)`、`s->panel.add(s->connectBtn)`、`last_field_bottom < btn_y`、`adbPushRemoteBtn`、`.kb.open` c_str 等）。

### T3 — 标准 ELF 打包脚本、示例源与仓库 `/store` 数据（P0）

- **Task ID**：`T3`
- **Dependencies**：`[T1]`（仅工程基础；脚本用纯 Python `struct/json/hashlib` 解析 ELF 节，独立可写）
- **Source Files**：
  - `tools/build_store.py`
  - `examples/elf_module/build.sh`、`examples/elf_module/meta.json`、`examples/elf_module/icon.hex`、`examples/elf_module/README.md`
  - `store_src/hello_demo/module.c`、`store_src/hello_demo/meta.json`、`store_src/hello_demo/icon.hex`
  - `store_src/mix_echo/module.c`、`store_src/mix_echo/meta.json`、`store_src/mix_echo/icon.hex`
  - `store/packages/hello_demo.elf`、`store/packages/mix_echo.elf`、`store/index.json`（由脚本生成并保留在仓库）
  - `tests/test_store_build.py`（本任务独占）
- **实现要点**：
  1. `tools/build_store.py` 纯 Python 标准库，三个互斥主模式：
     - `--inject RAW_ELF --meta meta.json --icon icon.bin -o OUT_ELF`（另加可选 `--force-reinject`：默认输入已有 `.act.meta` 或 `.act.icon` 直接报错拒绝叠同名节；显式 `--force-reinject` 时先 `objcopy --remove-section=.act.meta --remove-section=.act.icon` 再注入）。注入参数固定含 `--set-section-flags .act.meta=contents,readonly,noload` 与 `.act.icon=contents,readonly,noload`；注入后用纯 Python ELF 解析复核节存在、唯一、`type==1`、无 `0x2` flag、`sh_addr==0`、大小与源一致、不在任何 `PT_LOAD` 区间；输出先写同目录临时文件再 `os.replace`。
     - 默认打包模式：`--src store_src`（默认 `store_src/`）下每个含 `module.c` 的子目录：用 Xtensa gcc 按 `toolchain.module_cflags()`/`module_ldflags()` 同款参数（`-Iinclude` 与各自源目录）编译到构建目录 `.pio/store-build/<id>.unstripped.elf` → `strip --strip-debug --remove-section=.comment` → 严格校验该目录 `meta.json`（Python `object_pairs_hook` 拒重复键 + 与 C++ 完全一致的字段/长度/id/version/entry/icon/abi 规则）与 `icon.hex`（去空白后恰好 400 个 hex 字符 → 200B）→ 调 `--inject` 逻辑生成到临时 ELF → 原子写入 `store/packages/<id>.elf`（强制文件名基名 == `meta.id`）→ 按 `id` 升序生成 `store/index.json`（`ensure_ascii=False, indent=2`，UTF-8 无 BOM，`format_version=1`，每条字段 `id/name/version/author/description/size/sha256` 小写 hex，总大小 ≤32KB），先自读验证通过再原子替换正式 `index.json`。
       同时支持 `--pkgs DIR` 模式：不重编译，直接接收 `DIR` 下已注入的 `<id>.elf`，提取内嵌 meta 并验证文件名基名 == `meta.id` 后复制进 `store/packages/` 并生成索引。
     - `--check` 模式：**只读、零写盘**，纯 Python 不调用 objcopy/readelf/gcc：校验 `store/index.json` 自身 schema/`size`/`sha256` 格式/无重复 id/大小 ≤32KB；遍历 `store/packages/*.elf` 检查**无未收录孤儿 `.elf`** 且索引每个条目对应文件存在；对每个文件重算字节 `len` 与 `hashlib.sha256` 与索引一致；解析 ELF 节验证两节唯一、PROGBITS、无 `SHF_ALLOC`、`sh_addr==0`、不在 `PT_LOAD` 内、meta 大小 2..2048 无 BOM/NUL、icon 恰 200B；用带重复键拒绝 hook 的 `json.loads` 解析 `.act.meta` 并跑完整字段白名单/abi/entry/icon 校验；逐一比对 `meta` 与索引的 `id/name/version/author/description`（有可选字段时一致）以及 `size/sha256`。任何不一致打印明确原因到 stderr 并退出 1。
     - objcopy 定位顺序严格按 PRD：`XTENSA_OBJCOPY`（无效路径立即报错）→ `XTENSA_TOOLCHAIN_DIR`（依次试 `xtensa-esp32s3-elf-objcopy`、`xtensa-esp32-elf-objcopy`、`xtensa-esp-elf-objcopy`）→ `PATH` 同名工具 → 默认目录 `/opt/xtensa-esp/bin` 与 `~/.platformio/packages/toolchain-xtensa-esp-elf/bin`（兼容 `toolchain.py` 的前缀列表；`toolchain.py` 返回字典没放 objcopy 时由本脚本按 `gcc` 同目录推导 sibling `objcopy`）。`gcc/strip` 定位复用 `sys.path` 导入 `tests/elf/toolchain.py` 或同规则查找。
  2. 图标来源：从仓库现有 Tabler 图标数组 `src/icons_data.cpp`（按 `tools/gen_icons.py` 顺序取如 `IC_BOLT` 与 `IC_FOLDER` 对应 200B）在准备阶段提取并写成 `icon.hex` 文本（非手绘、避免 `.gitignore` 的 `*.bin` 忽略问题），提交 `icon.hex` 入库后 `build_store.py` 无需解析 C 数组。
  3. `store_src/hello_demo/module.c` 复用 `hello.c` 逻辑并加 `arg_view`（若有参数则混合长度影响返回值）；`store_src/mix_echo/module.c` 用 `api->arg_view(&n)` 读取首字节（若无参用默认常量）+ `host_mix(a,b)` + `log_write` 写固定串，含一个已初始化全局变量和一个 `.bss` 全局确保重定位覆盖。
  4. `examples/elf_module/build.sh` 默认产出打包版 `hello.elf`（保留 `.pio/elf-examples/` 输出目录），支持 `--bare` 输出不注入的裸 ELF；注入顺序先 strip 后 objcopy，元数据取脚本同目录 `meta.json`/`icon.hex` 转临时 bin；结尾跑 `readelf -h -r -d -S`。
  5. 生成真实产物并自检：在本机执行一次 `python3 tools/build_store.py` 生成两个 `.elf` 与 `index.json`，再执行 `python3 tools/build_store.py --check` 必须通过后才算 T3 完成（脚本与生成物都留在仓库）。
  6. `tests/test_store_build.py`：在临时目录复制/生成包测试；测试 `--check` 时构造去掉 Xtensa 工具链目录的 `PATH`（或 `PATH=""` 仅 `/usr/bin:/bin` 不含 objcopy 也能跑，因为 `--check` 纯 Python；确保环境变量 `XTENSA_OBJCOPY`/`XTENSA_TOOLCHAIN_DIR` 也清空）断言退出 0；复制 `store/` 到临时目录分别篡改：某包改 1 字节、`index.json` 改错 `size`、改错 `sha256`、加一个孤儿 `.elf`、删一个索引内包、复制改出第二个同名 `.act.meta` 节（可用 Python 构造或 objcopy 加不同内容后再改名测解析拒绝）→ 每次 `--check` 必须非零退出；对正包再跑一次 `strip --strip-debug` 验证 `.act.meta`/`.act.icon` 仍存在且元数据字节不变。
- **验收标准 / 对应测试**：
  - 独立运行：`python3 tests/test_store_build.py` → rc=0；`python3 tools/build_store.py --check` → rc=0（且在清空交叉工具链环境变量与对应 PATH 后仍 rc=0）。
  - `readelf -S store/packages/*.elf` 中 `.act.meta`、`.act.icon` 为 `PROGBITS` 且 `Flg` 无 `A`；`store/index.json` 的 `size/sha256` 与磁盘文件 100% 匹配。

### T4 — `appmgr` 管理器 Activity、固件 HTTPS/SD 适配与 Intent 路由闭环（P0）

- **Task ID**：`T4`
- **Dependencies**：`[T1, T2]`（消费 `act_meta.h`/`store_proto.h` 类型与 `module_elf.h` 扩展函数；`T1` 已注册 `appMgrApp`）
- **Source Files**：
  - `src/store_net.h`、`src/store_net.cpp`（固件 HTTPS 包流式下载器、索引拉取、SD POSIX `PkgFs` 与 `InspectHooks`）
  - `src/apps_appmgr.cpp`（`appMgrApp` 全部实现）
  - `src/elf_runner.cpp`（结果摘要回传收口与 `extra` 透传）
  - `src/apps_net.cpp`（设置项 case 14 改指 `appmgr`）
  - `tests/test_appmgr_intent.py`（本任务独占）
  - `tests/test_intent.py`（仅 T4 追加禁用全局名，不改原断言）
- **实现要点**：
  1. 按 3.5 实现 `store_net`：`HttpPkgSession` 用堆分配；`PkgFs.openWriteTrunc` 强制只开 `.part` 结尾路径；POSIX 转换统一 `toPosixSdPath` 防 `/sdcard/sdcard`；包下载最多 3 跳全 HTTPS 重定向（拒绝 `http://` 与 `//`），总墙钟预算 20s，循环内 `yield()`。
  2. 按 3.8 实现 `apps_appmgr.cpp`：`App` 初始化表 11 项写全，`tickMs=100`，`appMgrOnIntent` 与 `appMgrOnResult` 均非空；耗时下载/拉索引只在 `TICK` 中执行，`draw` 及其纯绘制子函数绝不出现网络/事务写接口；所有按钮坐标用 3.8 表格中的 `constexpr` 并 `static_assert` + `COMPONENT_ASSERT_TOUCHABLE`；两行的 `mgr.startActivity` 检查布尔返回，失败写 `notice` 不改 `view`。
  3. `elf_runner.cpp` 按 3.8 节加 `runArg` 与 `finishExecuted`：结果页两条 `finish` 路径改调 `finishExecuted`（保证 `data` 非空摘要），保留 `ELP_DETAIL` `!from_list` BACK 返回 `false` 走 `AppManager` 默认取消回传，不改 `elfRunnerApp.onResult == nullptr`。
  4. `apps_net.cpp` 只把 `kSetItems` 最后一项 `"原生模块"` 改为 `"应用管理"`、`case 14` 的 `mgr.startActivity(Intent(IA_OPEN, "elfrun"))` 改为检查 `if (!mgr.startActivity(Intent(IA_OPEN, "appmgr"))) s->msg = "无法打开应用管理";`；其余设置项索引、文案与 case 一律不动（保留 `"SD 卡升级固件"`）。
  5. `tests/test_intent.py` **只做增量**：在 `test_no_global_coupling` 的 `for sym in (...)` 元组末尾追加 `"g_appMgr", "g_storePath", "g_pendingPkg", "g_selectedPkgId", "g_importElfPath", "g_elfRunResult"`；原有函数、断言行数与条件一个不改。
  6. `tests/test_appmgr_intent.py`：
     - 定义带 `extra` 字段和栈深上限 6 的增强版 `FakeManager`（模型语义与 `manager.cpp:24-63` 一致：目标未注册或 `_n>=6` 返回 `False`；`push` 保存 `requestCode`；`finish` pop 后用保存的 `rc` 覆盖结果 `requestCode` 再调父 `onResult`；`back()` 模拟未消费 BACK 自动 `finish(Result(ok=False, data=""))`）。
     - 模型路由用例：① `appmgr -> files(IA_PICK_FILE, extra=".elf", rc=IR_PICK_ELF)` 选中 `/ext/a.elf` → `appmgr.onResult` 收到 `rc==4, ok=True, data="/ext/a.elf"` 并更新模拟安装列表；② 选文件取消 / 子页 BACK → 收到 `rc==4, ok=False`，已安装列表与选中态不变；③ `appmgr -> elfrun(IA_OPEN, data=pkgPath, rc=IR_RUN_ELF)` 确认执行返回摘要 → `appmgr.onResult` 收到 `rc==5` 且 `data` 非空摘要、栈深恢复原值；④ `elfrun` 详情未执行直接 BACK → `appmgr.onResult` 收到 `rc==5, ok=False, data==""`；⑤ `startActivity` 目标未注册和栈满 `_n==6` 两种返回 `False` → 模拟 `appmgr` 写错误 `notice` 且内部 `view/tab/selectedFile` 不变。
     - 生产源码契约断言（剥离注释后检查）：`apps_appmgr.cpp` 含 `IR_PICK_ELF`、`IR_RUN_ELF`、`.elf` 过滤 `Intent(IA_PICK_FILE, "files"`、`Intent(IA_OPEN, "elfrun"`；`appMgrApp` 初始化表最后两项均为函数名而非 `nullptr`；两处 `startActivity` 返回值赋给变量并 `if (!...)` 检查；`apps_appmgr.cpp` 不出现 `elfModuleRunFile(`、`mgr.pop(`；`appMgrDraw` 函数体及 draw 私有绘制函数体不含 `httpsGetRaw`、`http.GET`、`storeInstallItem(`、`storeImportLocal(`；`apps_remote.cpp` 实际调用 `sshAuthDecide` 与 `adbPairDecide` 且不含 AP-01/AP-03 旧语句；`apps_net.cpp` `case 14` 段含 `"appmgr"`。
- **验收标准 / 对应测试**：
  - `python3 tests/test_appmgr_intent.py`、`python3 tests/test_intent.py`、`python3 tests/test_static.py` 全部 rc=0。
  - 全量固件编译通过（本任务结束后 `appMgrApp` 符号已齐）：`python3 -m platformio run -e esp32s3`（或环境内 `pio run -e esp32s3`）rc=0 零编译 error（同时作为 T5 总验收第 1 条）。

### T5 — QEMU/POSIX 集成测试、反模式库与编译断言正反例、README 收口与全量测试接入（P0）

- **Task ID**：`T5`
- **Dependencies**：`[T2, T3, T4]`（汇总联调各模块产物并接入 `run_all.py` 与 README；不在本任务改前序任务的测试文件，除 `tests/run_all.py`）
- **Source Files**：
  - `tests/native/qemu_meta_elf_main.cpp`、`tests/native/posix_vfs_main.cpp`
  - `tests/test_ext_integration.py`（独占）
  - `docs/antipatterns.md`、`tests/compliance.py`、`tests/test_antipatterns.py`（独占）
  - `tests/antipatterns/cases.json`、`tests/antipatterns/source/*.snippet`（14 个）、`tests/antipatterns/compile_fail/*.cpp`（6 个）、`tests/antipatterns/compile_pass/*.cpp`（6 个）
  - `tests/test_readme_style.py`、`README.md`、`tests/run_all.py`（独占）
- **实现要点**：
  1. **ELF 内嵌+QEMU 真实执行闭环**：在集成测试函数内动态写一个测试 C 模块源码（或放 `tests/elf/modules/` 下新增文件——为避免文件清单外新增也可由 Python 写入 `.pio/ext-tests/src/mod_meta_app.c`，**推荐由测试 Python 写入 `.pio/ext-tests/` 构建目录**，这样不碰 `tests/elf/` 已有文件且无清单遗漏）：导出 `act_module_entry`，用 `arg_view` 读参数影响返回值、调 `log_write` 写固定标记、调 `host_mix` 计算可复算值，含已初始化全局变量和 `.bss`。交叉编译 → strip → 用 `tools/build_store.py --inject` 注入含中文 `name` 的 meta 和特定非全 0/全 1 200B 图标 → Python 检查 `readelf -S` 两节为 PROGBITS 且无 `A`、两节区间不在任何 `PT_LOAD` 内。
     - 把注入后的 ELF 字节生成 C 头（`static const uint8_t kElfBytes[]`）编译进 `tests/native/qemu_meta_elf_main.cpp`（freestanding 链接 `src/elf_loader.cpp`、`src/act_meta.cpp`、`tests/elf/xtensa_runtime.S`），在 QEMU 中：`actelf::elfLoad` 成功 → `elfCallEntry` 执行 `act_module_entry` 断言返回期望值和日志标记 → `elfUnload` 后活动映射计数为 0；并在同一 QEMU 进程内调用生产 `actMetaParse` 解析 `kElfBytes` 断言 `ACT_META_OK`、`id/version/name` 与源 JSON 一致、200B 图标 `memcmp==0`。这样**既验证真实执行又验证目标 32 位 Xtensa 架构下元数据解析一致**，且无需给 QEMU 写文件系统驱动。
     - 另对注入后 ELF 再执行 `strip --strip-debug` 断言两节仍存在、解析字段不变。
     - 更新版闭环：编译同一模块不同返回常量（v2 版本）→ 注入同 id 不同 version → POSIX 事务覆盖更新 → 用上述 QEMU 运行器分别跑更新前后的 ELF（把 ELF 字节写入临时 C 数组编译或生成小 runner 两次）确认更新后执行的是新版机器码。为节省时间：更新版机器码在 QEMU 验证一次（编译 v1/v2 两个 runner 或在 QEMU 测试二进制内嵌 `kElfV1` 与 `kElfV2` 两段字节依次运行验证各自返回值），POSIX 沙盒验证覆盖后磁盘文件哈希等于 v2 且能被解析。
  2. **真实 POSIX 文件事务 harness**：`tests/native/posix_vfs_main.cpp` 实现 `mkdtemp` 临时目录 VFS（路径映射为沙盒根目录下的 `/.act.data/modules/...`，`mkdir/open/read/write/close/rename/unlink/stat` 真系统调用），故障注入参数通过 CLI 传入（`--scenario <name> --sandbox <dir> --v1 <elf> --v2 <elf> --source <path>`），`InspectHooks` 的 `elfPrecheck` 直接读文件字节调生产 `actelf::elfInspect`（真生产预检代码），`readMeta` 直接读字节调生产 `actMetaParse`。每个子进程运行完由 Python 与 C++ 双重检查：沙盒模块目录中 `*.part` 数 == 0、`*.bak` 数 == 0；失败场景旧 `target` 文件 SHA-256 与测试前字节完全相同（或首次安装前不存在则仍不存在）；卸载只删模块目录文件，SD 其他目录源文件字节不变；自路径重复导入不产生 `.part`；构造 16 个 `.bin` + 多个 `.elf` 场景验证独立 ELF 扫描逻辑（扫描核心在 `module_elf.cpp` 依赖 Arduino，可用源码契约 + 纯文件名过滤函数验证 `.elf` 后缀筛选不被 `.part` 混淆）。
  3. **商店端到端与 ≥14 类故障矩阵**（假下载器 + POSIX 临时 VFS，全部跑生产 `storeInstallItem`/`storeIndexParse`/`storeBuildUrl`）：在 `posix_vfs_main.cpp` 实现脚本化假 `StoreDownloader`（记录每次请求的完整 URL 到文件/stdout 供 Python 核对；按预设脚本返回 200 包字节、HTTP 码、分段输出、超时标记、跳转变体——重定向场景在测试假下载器中模拟 HTTP 状态序列，同时源码契约断言固件 `store_net.cpp` 含 `HTTPC_DISABLE_FOLLOW_REDIRECTS` 与 HTTPS 跳转检查）。完整场景清单（≥20 个，覆盖 PRD 要求的 a~j 全部子项）：
     1) 200 完整包直连 URL 安装成功（断言请求 URL 精确为 `https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/packages/<id>.elf`）；
     2) 200 完整包默认代理 URL 安装成功（断言请求 URL 精确为 `https://gh-proxy.com/https://raw.githubusercontent.com/.../store/packages/<id>.elf`）；
     3) 备用代理 `ghproxy.net` URL 正确（含幂等验证）；
     4) HTTP 404 → 拒绝无残留；
     5) HTTP 403 限流 → 拒绝；
     6) HTTP 500 → 拒绝；
     7) 假下载器模拟合法 HTTPS 302 后 200 → 接受成功（生产重定向解析器单测另测 URL 解析纯函数）；
     8) 302 跳 `http://` 明文 → 拒绝（假下载器报告 `STORE_ERR_REDIRECT`/`URL_SCHEME`，同时固件源码契约断言拒绝 `http://`）；
     9) 连续 4 跳重定向 → 拒绝；
     10) 连接超时 `timedOut=true` → 拒绝报超时；
     11) HTTP 200 但中途断开只给一半字节 → `STORE_ERR_SIZE_MISMATCH`；
     12) 多给 1 字节（`size+1`）→ 拒绝（`TOO_LARGE` 或 `SIZE_MISMATCH`）；
     13) 字节数等于索引 `size` 但内容翻转 1 bit → `STORE_ERR_SHA256_MISMATCH`；
     14) size 与 sha256 都对但内嵌 `meta.id` 与索引 `id` 不同 → `STORE_ERR_META_ID`；
     15) 内嵌 `meta.version` 与索引不一致 → `STORE_ERR_META_VERSION`（`name` 不一致另有 1 例 `STORE_ERR_META_NAME`）；
     16) 内嵌缺 `.act.icon`（只 meta）→ 拒绝 `META_MISSING/META_INVALID`；
     17) 内嵌 `abi=2`（测试重算真实 size/sha）→ 拒绝 ABI；
     18) 坏 ELF 机器码头（把正常 meta/icon 注入到非合法 ELF 或篡改 ELF 后重算索引 size/sha）→ `elfPrecheck` 拒绝；
     19) 坏 `index.json`（非 JSON / 缺 `packages` / 超 32KB / 重复 `id` 各子例）→ 索引解析失败且**假下载器包体请求计数为 0**（只可能拉过索引）；
     20) 已存在旧版且哈希正常时，新版下载 sha 错/大小错/写盘第 N 字节失败/rename part→target 失败 → 旧版 SHA-256 逐字节不变且 0 `.part`/0 `.bak`；
     21) `sd` VFS 报未就绪（`ready=false`）→ `STORE_ERR_SD_NOT_READY` 且假下载器总调用计数为 0；
     22) 非 HTTPS `finalPkgUrl`（`http://...`）→ 拒绝且不发网络请求。
     每个场景统一在 Python 断言结束后沙盒目录 `glob("*.part")` 与 `glob("*.bak")` 为空（C++ 内部也自检一次）。
  4. **反模式文档、样本库与双向验证**：详见 8.2 与 8.3 节规则表，确保 AP-01..AP-14 编号、历史真实出处行号（注明“修复前约行号”）、五段式完整，`tests/compliance.py` 扫生产 `src/`、`include/` 全部 `.cpp/.h` 返回 0 违规。编译正反样本在宿主机 `g++ -std=c++17 -fsyntax-only` 与 Xtensa `xtensa-esp32s3-elf-g++ -std=gnu++17 -fsyntax-only`（对包含 `intent.h`/`component.h` 的样本用 `pio run -e esp32s3 -t compiledb` 提取真实固件编译 include/define flags，对纯头样本直接 `-Iinclude -Isrc`）双跑；每个失败样本 rc 非零且 stderr 含预期 `static_assert` 消息关键字，每个正对照 rc=0。超时设 `timeout=20` 秒。
  5. **README 更新与文风测试**：按 8.5 节内容清单与禁词规则重写相关段落并清理全文超量加粗；`tests/test_readme_style.py` 双向检查禁词/emoji/`——`/段落加粗和必备命令/关键词。
  6. **接入 `run_all.py`**：保持原 9 组元组内所有函数不删不改，新增第 10、11 组（精确映射见 8.4 节），使 `len(TESTS) == 11`；各测试函数失败抛异常让 `run_all.py` 现有 `[FAIL]` 汇总与退出码 1 生效，无 `try: skip` 静默通过。跑 `python3 tests/run_all.py` 11/11 通过，并跑 `python3 -m platformio run -e esp32s3` 固件编译 rc=0。
- **验收标准 / 对应测试**（直接对应 PRD 第 11 节 14 条量化验收）：
  - `python3 tests/test_ext_integration.py`、`python3 tests/test_antipatterns.py`、`python3 tests/test_readme_style.py` 单独运行均 rc=0。
  - `python3 tools/build_store.py --check` rc=0（无工具链 PATH 下也 rc=0）；篡包 1B/`size`/`sha256` 均非零。
  - `python3 tests/run_all.py` 输出 11 组全部 `[PASS]`、`11/11 通过`、退出码 0；`python3 -m platformio run -e esp32s3` 退出码 0。
  - 既有 `tests/test_intent.py` 与 `tests/test_static.py` 的 `git diff` 只含新增断言/禁用符号，无任何旧断言删除或放宽；`IC_COUNT==42`、布局与 `uiTabs` 字面量原样在。

## 8. Shared Knowledge（跨任务共享规范：断言、反模式规则、测试矩阵、README 文风）

### 8.1 `static_assert` 完整落点清单

| 文件 | 必须加入的编译期断言（示例表达式，消息用英文短句便于 stderr 匹配） |
|---|---|
| `src/intent.h` | `static_assert(IR_NONE==0 && IR_PICK_KEY==1 && IR_PICK_PUSH==2 && IR_PICK_FILE==3, "existing IntentRequest values");`；`static_assert(IR_PICK_ELF==4 && IR_RUN_ELF==5 && IR_PICK_ELF>IR_PICK_FILE && IR_RUN_ELF>IR_PICK_ELF, "IntentRequest values must be unique and appended");`；`static_assert(IA_PICK_FILE == 5, "IntentAction values unchanged");`（核对：`IA_NONE=0,IA_OPEN=1,IA_PLAY=2,IA_EDIT=3,IA_VIEW=4,IA_PICK_FILE=5`，正确） |
| `src/elf_format.h` | `static_assert(SHT_PROGBITS == 1 && SHT_STRTAB == 3 && SHF_ALLOC == 0x2u, "ELF section constants");`；保留并并列 `sizeof(ShdrDisk)==40 && sizeof(EhdrDisk)==52` |
| `src/auth_policy.h` | `static_assert(SSH_AUTH_PASS == 0 && SSH_AUTH_KEY == 1, "auth method values");`；`static_assert(USE_PASSWORD == 0 && USE_KEY == 1 && REJECT == 2, "auth action values");`；`static_assert(AUTH_ERR_COUNT > 1 && AUTH_ERR_COUNT <= 16, "auth err range");`；`static_assert(ADB_PAIR_DIRECT == 0 && ADB_PAIR_RUN == 1 && ADB_PAIR_INVALID == 2, "adb pair enum");`；`static_assert(sizeof(SshAuthKeyState::keyPath)` 不可用非静态写法，用 `static_assert(sizeof(((SshAuthKeyState*)nullptr)->keyPath) == 128, "key path cap");`） |
| `src/act_meta.h` | 3.3 已列的全部 `ActPkgMeta` 字段尺寸/`sizeof(ActPkgMeta)==453` 断言；`ICON_BYTES==200 && ICON_PX==40 && ICON_STRIDE==5`、`ACT_ICON_BYTES==ICON_BYTES`；`ACT_META_MAX_BYTES` 128..8192；`ACT_MODULE_API_VERSION>=1u`、`ACT_META_FORMAT_VERSION==1u`；`ACT_META_STATUS_COUNT == 5`、`ACT_META_ERR_OK == 0 && ACT_META_ERR_COUNT > 1 && ACT_META_ERR_COUNT <= 64`；`ACT_SHNUM_MAX <= 512`、`ACT_JSON_MAX_DEPTH >= 4` |
| `src/store_proto.h` | `STORE_MAX_PKG_BYTES` 4096..1048576、`STORE_INDEX_MAX_BYTES` 1024..65536、`STORE_INDEX_MAX_ITEMS` 4..128、`APP_PKG_MAX` 16..64、`STORE_URL_MAX` 256..1024；`sizeof(StoreItemMeta)==396` 与偏移断言；`STORE_OK==0 && STORE_ERR_COUNT>1 && STORE_ERR_COUNT<=64`；`STORE_MAX_REDIRECTS == 3` |
| `src/module_elf.h` | `sizeof(AppPkgEntry)==500`；`offsetof(AppPkgEntry, icon)==296 && offsetof(AppPkgEntry, metaStatus)==496`；`APP_PKG_MAX == 32`（默认定案值）且 `ACT_MODULE_MAX == 16`（防止误改旧上限） |
| `src/apps_remote.cpp` | `COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_H)`、`COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_BTN_H)`（保留原有触控尺寸断言）与 `static_assert(CFG_Y0 + 4*(CFG_H+CFG_GAP) + CFG_H < CFG_BTN_Y, "5th field above connect button");`、`static_assert(!sshAuthMayFallbackToPassword(), "key auth never falls back to password");` |
| `src/apps_appmgr.cpp` | 每个固定按钮 `COMPONENT_ASSERT_TOUCHABLE(w, h)`；所有行/按钮 `constexpr` 坐标 `static_assert(x>=0 && y>=0 && x+w<=SCR_W && y+h<=SCR_H)`；固定行矩形互不重叠断言（用常量矩形表或相邻行间距静态断言，如 `static_assert(44 + 4*24 + 22 < 168, "list rows above action buttons");`、`static_assert(146 + 22 < 174, "detail buttons above back");`、`static_assert(84 + 3*22 + 20 < 176, "store rows above bottom buttons");`） |

C++ 标准注意：不要用 `ActPkgMeta().id` 在非 `constexpr` 上下文或 `sizeof` 外做常量表达式；本设计统一写 `sizeof(((Type*)nullptr)->member)`（C++ 标准允许的 `sizeof` 不求值操作数）与 `<cstddef>` 的 `offsetof(Type, member)`（POD 标准布局类型合法；纯头若用 `offsetof` 需 `#include <stddef.h>` 已有）。

**编译期正反样本设计**（`tests/antipatterns/compile_fail/` 与 `compile_pass/`）：

| 样本名（`_fail` 与 `_pass` 成对） | 编译附加宏/源码内容 | 预期失败消息关键字 / 通过条件 |
|---|---|---|
| `icon_bytes`（`-DACT_ICON_BYTES=201` 驱动生产头断言） | `fail` 文件只 `#include "act_meta.h"`，由测试脚本传 `-DACT_ICON_BYTES=201`；`pass` 传 `-DACT_ICON_BYTES=200` 或不传 | fail：`icon bytes must be 200`（生产 `act_meta.h` 断言触发）；pass：rc=0 |
| `meta_max_bytes`（宏覆盖驱动生产断言） | `-DACT_META_MAX_BYTES=99999` 对 `#include "act_meta.h"` | fail：`meta max bytes range`；pass 用默认宏 rc=0 |
| `store_pkg_limit`（宏覆盖驱动生产断言） | `-DSTORE_MAX_PKG_BYTES=2097152` 对 `#include "store_proto.h"` | fail：`store package byte limit`；pass 用默认 524288 rc=0 |
| `intent_req`（检查请求码唯一关系断言） | `#include "intent.h"`，`static_assert(IR_PICK_ELF == IR_PICK_FILE, "IntentRequest values must be unique and appended");`；pass 写 `IR_PICK_ELF > IR_PICK_FILE` | fail：`IntentRequest values must be unique and appended`（也可直接由模板冲突触发，消息含该串）；pass rc=0 |
| `touch_box`（直接调生产宏） | `#include "component.h"`，`COMPONENT_ASSERT_TOUCHABLE(39, 20);`；pass 写 `COMPONENT_ASSERT_TOUCHABLE(40, 20);` | fail：`touch component smaller than 40x20 is rejected`；pass rc=0 |
| `meta_layout`（布局断言反例） | `#include "act_meta.h"`，`static_assert(sizeof(ActPkgMeta) == 455, "ActPkgMeta byte layout");`；pass 写 `== 453` | fail：`ActPkgMeta byte layout`；pass rc=0 |

> 纯头 4 组（icon/meta_max/store_pkg/meta_layout）直接在 x86 `g++ -fsyntax-only -Iinclude -Isrc` 和 Xtensa `g++ -std=gnu++17 -fsyntax-only -Iinclude -Isrc` 各跑一遍；`intent.h` 与 `component.h` 依赖 Arduino 的 2 组用 Xtensa 编译器加 compiledb 提取的真实 include/define flags 跑（`intent.h` 同时也可在纯 x86 无法直接编时不强跑 x86，而 Xtensa 正反组跑齐；`bad_touch_box` 在 Xtensa 真实头下正反验证最准确）。所有编译都用 `-fsyntax-only`（秒级、无链接依赖）并捕获 `stderr`，严禁仅凭“文件少分号导致报错”判通过——正对照组文件除断言条件外**字节级结构相同**，证明失败确由 `static_assert` 引起。

### 8.2 反模式库结构与 `docs/antipatterns.md` 条目（AP-01..AP-14）

目录固定如下（`.snippet` 不是 `.cpp`，PlatformIO 与 g++ 批编译都不会误吃）：

```text
docs/antipatterns.md
tests/compliance.py
tests/antipatterns/
  cases.json
  source/
    AP-01_auth_cancel_clears_key.snippet
    AP-02_ssh_silent_pass_fallback.snippet
    AP-03_adb_code_silent_truncate.snippet
    AP-04_cross_app_global.snippet
    AP-05_bypass_activity_api.snippet
    AP-06_double_reloc.snippet
    AP-07_scan_auto_exec.snippet
    AP-08_exec_in_psram.snippet
    AP-09_unverified_download_commit.snippet
    AP-10_part_file_leak.snippet
    AP-11_ui_invalid_box.snippet
    AP-12_nul_overread.snippet
    AP-13_unaligned_elf_deref.snippet
    AP-14_plaintext_http_url.snippet
  compile_fail/
    icon_bytes.cpp
    meta_max_bytes.cpp
    store_pkg_limit.cpp
    intent_req.cpp
    touch_box.cpp
    meta_layout.cpp
  compile_pass/
    icon_bytes.cpp
    meta_max_bytes.cpp
    store_pkg_limit.cpp
    intent_req.cpp
    touch_box.cpp
    meta_layout.cpp
```

`compile_fail` 与 `compile_pass` 各 6 个 `.cpp` 并按文件名一一配对（测试按 stem 配对同名文件），全部归 T5；`cases.json` 中 compile 条目也列全这 6 对。

`docs/antipatterns.md` 每条严格按固定五段：**编号与名称 / 典型代码片段 / 后果与根因（写 ESP32-S3 无 MMU、Xtensa 非对齐、windowed ABI、FATFS rename、认证降级等具体根因）/ 正确写法 / 对应拦截测试（`rule_id` 或测试函数名）**。14 条对应关系：

| AP / `rule_id` | 典型违规内容 | 出处与根因 | 拦截方式 |
|---|---|---|---|
| AP-01 `auth_cancel_clears_key` | `s->keyPath = r.ok ? r.data : "";` | **本仓库历史真实**：`apps_remote.cpp` 修复前第 790 行（`rmOnResult`）。取消选择清空路径并连带下次落密码 | 规则扫描 + C++ `sshKeyPickApply` mutant（`pick_cancel_clear`） |
| AP-02 `ssh_silent_pass_fallback` | `if (keyPath.length() && keyLoaded) connectKey(); else connectPass();` / `key.type != NONE` 塌陷进密码 | **本仓库历史真实**：`apps_remote.cpp` `PH_CONNECTING` 修复前约 582-588 行与 `rmOnResult` 加载失败清空 key | 规则扫描 + C++ `badAuthDecide` mutant（keyLoaded=false 返回 PASS 被矩阵判 fail） |
| AP-03 `adb_code_silent_truncate` | `if (s->adbPairCode.length() < 6) s->adbPairCode = "";` | **本仓库历史真实**：`apps_remote.cpp` 键盘回调修复前约第 563 行；`adbPairSubmit` 长度非 6 直落 5555 直连 | 规则扫描 + C++ 配对状态 mutant（把 INVALID 当 DIRECT 调直连计数断言失败） |
| AP-04 `cross_app_global` | `extern String g_selectedPkgPath;` 在 `appmgr`/`files` 间传包路径 | 无 MMU 单地址空间全局变量跨生命周期悬挂，绕过 Intent 契约 | 源码规则 `cross_app_global` + `test_intent.py` 禁用名扩充 |
| AP-05 `bypass_activity_api` | `appmgr` 直接调 `elfModuleRunFile(...)` 跳过确认页或 `mgr.pop()` 弹栈 | 绕过 `elfrun` 二次确认和 `AppManager::finish` requestCode/onResult 协议 | 源码规则 `bypass_activity_api`（调用点白名单仅 `elf_runner.cpp`） |
| AP-06 `double_reloc` | 同时遍历 `DT_RELA`（PT_DYNAMIC）和 `SHT_RELA`（shdr `type==4`）对 `R_XTENSA_RELATIVE` 执行两次 `*P = load_bias + *P` | `elf_loader.cpp` 契约是加数在目标初值 `*P = bias + *P`；执行两次变成 `2*bias + *P`，指针指到错误地址，无 MMU 下跳飞 | 源码规则 `double_reloc`（同文件同时出现 `DT_RELA` 与 `SHT_RELA`/shdr type 4 重定位应用）+ 测试内双次应用模型断言判错 + 原 `test_elf_loader.py` 回归 |
| AP-07 `scan_auto_exec` | 在 `modulesScan`/`appPkgsScan`/列表刷新/`onIntent` 中调 `elfModuleRunFile` | 扫描发生在开屏/进页面路径，无用户确认直接执行无沙箱机器码 | 源码规则 `scan_auto_exec`（提取函数体匹配扫描/onIntent 函数名含 Run/CallEntry） |
| AP-08 `exec_in_psram` | `alloc_exec` 中用 `heap_caps_malloc(size, MALLOC_CAP_SPIRAM)` 或内部 RAM 不够回退 SPIRAM 后跳转 | ESP32-S3 Octal PSRAM 不具备取指执行属性（必须 `MALLOC_CAP_INTERNAL\|MALLOC_CAP_EXEC`），执行即异常 | 源码规则 `exec_in_psram`（限定 `*alloc_exec*` 函数体或同次调用同时含 SPIRAM 与 EXEC 标志，不误伤 `audio.cpp`/`screensaver.cpp` 的 SPIRAM 数据缓冲） |
| AP-09 `unverified_download_commit` | 不看 HTTP 200/不比 size 和 sha256，直接 `SD_MMC.open(...".elf", FILE_WRITE)` 写正式包（或先 unlink 正式包再写） | 截断/错误页（如代理 403 HTML）直接覆盖唯一可用旧包 | 源码规则 `unverified_download_commit` + C++ 坏提交策略 mutant（跳过 sha 校验导致坏包安装测试判 fail） |
| AP-10 `part_file_leak` | 下载失败函数里 `if (!ok) return false;` 留下 `<id>.elf.part` 不清理，或临时文件命名成以 `.elf` 结尾被扫描器当正式包 | `.part` 占 SD 空间且中断状态不可见；临时名以 `.elf` 结尾混入 `modulesScan` | 源码规则 `part_file_leak`（含 `.part` 打开函数中的裸 `return false;` 且无清理调用）+ 所有事务测试 0 `.part`/0 `.bak` 断言 |
| AP-11 `ui_invalid_box` | `uiOutlined(c, 5, 190, 40, 20)` 越界、`CBox(2,30,39,20)` 39 宽、或写 `CBox(5, 150, 99+2, 20)` 绕过纯数字正则 | 墨水屏仅 200×200，触控框小于 40×20 命中难、越界画写破坏布局 | 规则 `ui_invalid_box`（安全常量表达式求值支持 `+ - * /`，识别 `99+2`）+ `COMPONENT_ASSERT_TOUCHABLE` 编译正反测试 |
| AP-12 `nul_overread` | 对非 NUL 结尾 `.act.meta` 节指针直接 `strlen(metaRaw)` / `strstr(metaRaw, "\"id\"")` | `.act.meta` 契约不带 NUL，向后读会越过 `sh_size` 读到相邻节甚至缓冲区外 | 规则 `nul_overread` + 对紧跟非零/哨兵字节的非 NUL 切片调用 `actMetaParse`（ASan 下验证不越界） |
| AP-13 `unaligned_elf_deref` | `uint32_t shoff = *(const uint32_t*)(buf + 32);`（偏移 32 或构造非对齐偏移 `p+off`） | Xtensa 非对齐 32 位加载触发 `LoadStoreError` 异常；x86 UBSan 也会报 misaligned | 源码规则 `unaligned_elf_deref`（匹配 `*(const uint32_t*)(expr)` 强转即解引用）+ 字节拼接 `rd32le` 正例 |
| AP-14 `plaintext_http_url` | `String url = "http://mirror.example/store/x.elf";` 或代理前缀 `"http://gh-proxy.com"` | 明文下载可被中间人替换包或诱导降级跳转，违反全链路 HTTPS | 规则 `plaintext_http_url`（只匹配带主机内容的 `"http://..."` 字面量，不匹配现有 `startsWith("http://")` 拒绝判断）+ `storeBuildUrl` 纯函数拒绝 `http://` 测试 |

### 8.3 `tests/compliance.py` 确定性实现规范（保证“样本命中、生产 0 误伤”）

1. 纯 Python 标准库，无 AI/模糊语义判断。提供公开函数：
   - `scan_source_text(text: str, filename: str = "") -> list[str]`：返回**排序去重后的 `rule_id` 字符串列表**（如 `["auth_cancel_clears_key"]`）。
   - `scan_repository(root: str = ROOT) -> dict[str, list[tuple[str, str]]]`：遍历 `src/` 与 `include/` 所有 `.cpp/.h`，返回 `{rule_id: [(relpath, snippet_line), ...]}`，测试断言 `sum(len(v) ...) == 0`。
2. **双视图词法器 `split_views(text)`**（一次性状态机扫描 C++ 字符流）：
   - 识别 `'...'` 字符字面量与 `"..."` 字符串字面量（处理 `\\` 与 `\"` 转义），识别 `//` 到换行注释与 `/* ... */` 块注释。
   - 视图 `code`：注释替换为等量空白（保留换行），字符串/字符字面量的引号之间内容替换为空白（保留引号外壳或整段替换为空格）。**标识符与语法规则只在 `code` 上跑**，因此字符串里写一句 `"s->keyPath = r.ok ? r.data : \"\""` 不会误报。
   - 视图 `withStrings`：注释替换为空白，字符串字面量原样保留。只有 `plaintext_http_url`（匹配 URL 字面量）与 `unverified_download_commit`（匹配 `.elf` 路径字符串开 FILE_WRITE）使用它。
3. 辅助 `iter_functions(text)`：用正则找函数头 `\b([\w:~]+)\s*\([^;{}]*\)\s*(?:const\s*)?\{` 并花括号配对提取 `(name, body_start, body_end, body_code)`（跳过控制语句关键字 `if/for/while/switch/catch`）。源码规则只在该函数体内匹配指定模式，结果按 `filename` 上下文做精确白名单（例如 `filename` 结尾为 `/elf_runner.cpp` 或等于 `elf_runner.cpp` 时，AP-05 对其中 `elfModuleRunFile(` 调用放行；`filename=""` 的独立样本默认非白名单文件，必须拦截）。

规则表精确匹配定义（均先在 `src/`+`include/` 当前代码验证 0 命中，再在 AP 样本验证精确命中自身 `rule_id`）：

| `rule_id` | 视图/范围 | 匹配条件（正则均在剥离注释后的对应视图上运行） |
|---|---|---|
| `auth_cancel_clears_key` | `code` 全文 | `keyPath\s*=\s*[^;\n]{0,40}\?\s*[^:;\n]{0,40}:\s*` 且左值所在行含 `r.ok`（或通用模式 `\bkeyPath\s*=\s*r\.ok\s*\?\s*r\.data\s*:\s*`）；同时禁止任何 `if\s*\(\s*!\s*r\.ok\s*\)\s*(?:\{\s*)?[^;]{0,40}keyPath\s*=\s*` |
| `ssh_silent_pass_fallback` | `code` | `if\s*\([^)]*\bkeyPath(?:\.length\(\))?\b[^)]*&&[^)]*(?:keyLoaded|key\.type|key\.key\.type)[^)]*\)`，或该条件配 ternary `connectWithKey`/`connectKey` 的 `else` 分支含 `\.connect\s*\(`。生产 `apps_remote.cpp` 改为先算 `keyOk` 调 `sshAuthDecide`，无这种 `if(keyPath.length() && ...)` 写法 |
| `adb_code_silent_truncate` | `code` | `\b(?:\w+->)?\w*PairCode\.length\(\)\s*<\s*6\s*\)\s*(?:\{\s*)?(?:\w+->)?\w*PairCode\s*=\s*`（样本含 `s->adbPairCode.length() < 6`） |
| `cross_app_global` | `code` | 出现禁用名 `\b(?:g_appMgr|g_storePath|g_pendingPkg|g_selectedPkgId|g_importElfPath|g_elfRunResult|g_selectedSshKeyPath|g_selectedPkgPath)\b`，或 `extern\s+(?!volatile\s+bool\s+g_(?:powerOffReq|deepSleepReq)\b)[^;\n=]*\bg_\w+` |
| `bypass_activity_api` | `code` 函数体/全文 | 非定义、非白名单 `elf_runner.cpp` 文件中的调用 `\belfModuleRunFile\s*\(`（跳过前 20 字符匹配 `\bbool\s+$` 的函数声明/定义），或跨文件调用 `\b(?:elfRunnerEvent|elfRunnerOnIntent|filesOnIntent|filesEvent)\s*\(`（排除其定义文件），或 `filename` 为 `apps_appmgr.cpp`（或样本中 `bypass` 函数内）出现 `\bmgr\.pop\s*\(\s*\)`。为避免样本同时触发 `scan_auto_exec`，样本函数名用 `openRunNow`（不匹配 Scan/OnIntent 名单） |
| `double_reloc` | `code` | 同一文本同时含 `\bDT_RELA\b` 与（`\bSHT_RELA\b` 或 `\bsh_type\s*==\s*4\b` 或 `\.type\s*==\s*4\b` 在重定位循环语境）——简化为同时出现 `\bDT_RELA\b` 与 `\bSHT_RELA\b`（样本两个宏都用；生产全仓 `SHT_RELA` 0 出现，因为 `elf_loader.cpp` 只走 `PT_DYNAMIC/DT_RELA`） |
| `scan_auto_exec` | `code` 函数体 | `iter_functions` 的函数名匹配 `(?:modulesScan|appPkgsScan|appPkgScan|scan\w*|\w*[Ss]can|refreshList|\w*OnIntent|onIntent)` 且函数体内出现 `\b(?:elfModuleRunFile|elfCallEntry|elfRun)\s*\(` |
| `exec_in_psram` | `code` 函数体+全文 | 函数名含 `alloc_exec` 且函数体内含 `MALLOC_CAP_SPIRAM`；或全文 `heap_caps_malloc\s*\([^;)]*(?:MALLOC_CAP_SPIRAM[^;)]*MALLOC_CAP_EXEC\|MALLOC_CAP_EXEC[^;)]*MALLOC_CAP_SPIRAM)` |
| `unverified_download_commit` | `withStrings` | `SD_MMC\.open\([^;\n]*\.elf"[^;\n]*FILE_WRITE` 或 `fopen\([^;\n]*\.elf"[^;\n]*"[wa]`（`.elf.part"` 字符串结尾不是 `.elf"` 所以不会命中） |
| `part_file_leak` | `code`（字符串视图辅助判断 `.part`） | 在 `iter_functions` 函数体 `withStrings` 中含 `\.elf\.part` 或 `openWriteTrunc`，且 `code` 函数体内含裸 `return false;`（不匹配 `return fail...`），且函数体不含 `cleanupPart`/`remove(`/`unlink(`。生产 `store_proto.cpp` 的失败函数一律 `return failInstall(...)`/`return failCopy(...)`（在 return 前内部完成清理），故 0 命中 |
| `ui_invalid_box` | `code` | 用 Python `ast.parse` 白名单求值器（只允许整数常量与 `+ - *` 及整除括号一元负号）解析每行/跨行调用 `uiOutlined`/`uiCard`/`CBox` 的前 5/4 个坐标参数；若能静态求出 `(x,y,w,h)`，检查 `x>=0 && y>=0 && w>=40 && h>=20 && x+w<=200 && y+h<=200`，违反即命中（已用脚本实测当前全部 `.cpp` 这种参数 0 违规） |
| `nul_overread` | `code` | `\b(?:strlen|strstr)\s*\(\s*(?:metaRaw|rawMeta|metaSec|metaSecPtr|secMetaRaw)\b`；另外若 `filename` 以 `act_meta.cpp` 结尾，则全文出现 `\bstrlen\s*\(` 或 `\bstrstr\s*\(` 也命中（强制生产解析器只用切片长度） |
| `unaligned_elf_deref` | `code` | `\*\s*\(\s*(?:const\s+)?(?:u?int(?:16|32)_t)\s*\*\s*\)\s*\(`（精确匹配 `*(const uint32_t*)(p + off)`；`elf_loader.cpp` 内 `*p32` 不带强转括号故不命中） |
| `plaintext_http_url` | `withStrings` | `["']http://[^"'\s]+["']`（匹配 `"http://mirror..."` 等带内容 URL；现有 3 处拒绝判断都是精确字符串 `"http://"` 后紧跟引号，`[^"']+` 需至少 1 个字符所以 0 命中） |

`tests/antipatterns/cases.json` 与测试断言：
- `cases.json` 顶层含 `version: 1` 和 `cases: [...]`，每条字段：`{"id":"AP-01","rule_id":"auth_cancel_clears_key","kind":"source","file":"source/AP-01_auth_cancel_clears_key.snippet","expect":"reject"}`；对 AP-01/02/03/09 另在 `behavior_cases` 或同列表 `kind:"behavior"` 条目（`"mutant":"auth_fallback"` / `"pick_cancel_clear"` / `"pair_invalid_direct"` / `"commit_no_sha"` 等）指定 mutant 名。`compile` 正反文件列表也可写进 `compile_cases`（含 `expect_flags`、`keyword`、`passes`）。
- 测试方向 A（样本必拦）：
  - 每个 `kind=="source"` 文件**逐个单独读取**调 `scan_source_text(text, "sample/" + basename)`，断言 `declared_rule in result`（满足 PRD 包含语义），并进一步断言 `set(result) == {declared_rule}`（精确单规则命中，防张冠李戴）。设计样本时把代码写干净，避免 AP-05 样本同时含 AP-07 函数名等交叉触发。
  - 对 AP-06/AP-10 等行为样本可在同一条 source 片段上验证；对 `kind=="behavior"` 条目调用已编译的原生单测二进制 `native_ext_unit --mutant-one <mutant_name>`（或在 `--mutant` 一次输出 `MUTANT_CAUGHT <name>` 汇总里核对每个名字都出现），断言每个坏实现都被同一套测试断言判失败。
  - 编译样本：`compile_fail/*.cpp` 每个返回码非 0 且 stderr 同时含 `"static assertion failed"`（或 `"static_assert"`）与该样本声明的关键字；`compile_pass/` 同名文件在相同 include flags（仅替换对应宏/断言条件）下返回码为 0。
- 测试方向 B（生产零误伤）：
  - `scan_repository` 扫 `src/` 与 `include/` 全部 `.cpp/.h` 返回总违规数 `==0`；测试额外加正对照证明检查器没坏：构造 `clean_snippet`（合规写法）传入 `scan_source_text` 返回 `[]`，以及把每个样本中字符串里的假违规文本放进字符串字面量变量 `const char* doc = "...";` 时 `code` 视图规则不误报（URL 字面量规则测试单独用纯 http URL 字符串验证会命中）。
  - 反向断言 `apps_remote.cpp` 不再含 `s->keyPath = r.ok ? r.data : "";` 与 `s->adbPairCode.length() < 6) s->adbPairCode = "";`。
  - 断言 `docs/antipatterns.md` 含 `AP-01` 到 `AP-14` 每个编号和 12+ 个 `rule_id` 字面量，以及 `"apps_remote.cpp"`、`"582"`、`"790"`、`"563"` 等历史出处说明（标注“修复前约行号”以免精确行号字面差异争议；测试匹配文件名和关键符号如 `r.ok ? r.data` 即可）。

### 8.4 测试矩阵汇总与 `run_all.py` 接入（固定 11 组）

测试矩阵覆盖核对：
- 认证矩阵：布尔输入穷举（`authMethod∈{0,1}` × `hasPassword` × `hasKeyPath` × `keyLoaded` = 16 组）+ 非法 `authMethod`（2、255）+ 私钥选择 3 状态转换 + 清除 + NVS 迁移 4 组合，远超 ≥12 下限。
- ADB：空串、纯空格、6 位全数字、`000000`、5 位、7 位、`12a456`、内嵌空格 `"12 3456"`、带首尾空白的 6 位 `" 123456 "`（trim 后合法 RUN，固定该行为写测试）、空指针防护；动作调用计数包装测试（INVALID → pair=0/connect=0；DIRECT → pair=0/connect=1；RUN 成功 → pair=1/connect=1；RUN 配对失败 → pair=1/connect=0）。
- Fuzz：合法 meta JSON、合法带元数据 ELF（~2.3KB）、合法商店 `index.json` 三个语料分别做**所有 cut point 前缀截断**（x86 ASan/UBSan 下全量逐长度调用）；另加固定 PRNG（如 xorshift32 固定种子 `0x5eed1234`）**每个解析器各 ≥2000 次**随机 1~8 字节翻转/插入模拟变异（C++ 内对固定数组做定长变异避免动态 vector），断言不崩、无 UB，且返回成功时所有字段二次校验合法、错误码枚举值 `< *_COUNT`。
- 所有 x86 单测同时链接/运行生产 `ssh_crypto.cpp`，`test_ext_integration.py` 的 POSIX harness 直接链接生产 `elf_loader.cpp` 做 `elfInspect` 预检——解析器、哈希、ELF 预检、安装事务**全是真实生产 C++ 代码**，Python 只造夹具、算期望哈希/长度、起子进程和核对退出码/文件字节，绝不在 Python 重写规则冒充单测。

`tests/run_all.py` 修改方式：保留原 9 组 `TESTS` 元素原封不动，文件顶部新增 5 个测试模块 import（`test_ext_unit`、`test_store_build`、`test_appmgr_intent`、`test_ext_integration`、`test_antipatterns`、`test_readme_style` 共 6 个模块），在 `TESTS` 列表末尾追加 **2 个组元组**：

```python
    # 第 10 组（索引 9）：纯 C++ 单元双跑 + 打包脚本自洽
    ("外置应用纯逻辑单元与商店构建", test_ext_unit.test_native_unit,
     test_ext_unit.test_qemu_unit, test_store_build.test_store_build_and_check),
    # 第 11 组（索引 10）：QEMU/POSIX 集成、Intent 路由、反模式双向与 README 文风
    ("外置商店集成合规与文档文风", test_ext_integration.test_elf_embed_qemu,
     test_ext_integration.test_posix_txn_and_store_faults,
     test_appmgr_intent.test_appmgr_intent_routing,
     test_appmgr_intent.test_appmgr_source_contracts,
     test_antipatterns.test_antipatterns_bidirectional,
     test_readme_style.test_readme_style),
```
- 预期 `len(TESTS) == 11`（原 9 组 + 新 2 组），README 写“全量 11 组测试”。
- 每个新增测试模块都写 `if __name__ == "__main__":` 顺序调用自己的全部 `test_*` 入口并打印 PASS，支持单独命令复现：
  - `python3 tests/test_ext_unit.py`
  - `python3 tests/test_store_build.py`
  - `python3 tests/test_appmgr_intent.py`
  - `python3 tests/test_ext_integration.py`
  - `python3 tests/test_antipatterns.py`
  - `python3 tests/test_readme_style.py`
- 所有测试产物写到 `.pio/ext-tests/`、`tests/out/`（`.gitignore` 已忽略 `.pio/`；`tests/out/` 已存在，确认不把编译大二进制当源码提交；测试前清旧二进制防陈旧链接缓存）。临时 Python 沙盒统一 `tempfile.TemporaryDirectory()` 并 `try/finally` 清理。
- 缺交叉工具链或 `qemu-xtensa` 时：`toolchain.find_toolchain()`/`find_qemu()` 直接抛 `RuntimeError`，测试脚本不捕获成跳过；`run_all.py` 现有异常捕获打印 `[FAIL]` 并令总退出码为 1。固件编译单独命令验证：`python3 -m platformio run -e esp32s3`（或装有 pio 脚本的环境 `pio run -e esp32s3`）。

### 8.5 README 更新结构与文风自动检查规则

#### 结构调整与事实修正

1. 「桌面与输入」：`19 个应用` 改为准确的 **`21 个内置入口（含「应用」管理器）`**（当前代码核实 `launcher=true` 原有 20 个，加入 `appmgr` 后 21 个，3 页 9/9/3）。
2. 「SD 卡文件」表：`/icons.bin` 的 `42×2000 = 8400 字节` 改为 **`42×200 = 8400 字节`**；新增行 `/.act.data/modules/<id>.elf`（规范外置应用安装位置，同目录 `.part/.bak` 仅事务期短暂存在）与商店源配置说明（NVS `"store"` namespace）。
3. 「远程（SSH / ADB / NC）」：
   - 改写原“「不使用密钥（密码登录）」清除选择”的错误说法；写清显式「认证」行弹层 3 个入口（使用密码登录 / 选择 SD 私钥 / 两次确认清除已选私钥）、当前生效方式标签、取消选择保留原私钥、新私钥加载失败保留原配置、私钥模式绝不回退密码（公钥被拒直接报“私钥认证失败”）、密码模式即使存有私钥也用密码。
   - 写明只支持未加密 Ed25519/RSA PEM、签名用 ESP32 PSA Crypto、密码明文存 NVS、主机密钥指纹仅打印不做严格校验的既有事实。
   - 补 ADB 规则：“配对码 6 位数字或留空直连 5555；非空但不是 6 位数字会明确报错且不发起配对/连接”。
4. 「原生 ELF 模块（实验性）」升级为「外置 ELF 应用与商店」章节（保留原有能力/ABI 段落要点）：
   - ELF32 Xtensa `ET_DYN` 裸格式、入口 `act_module_entry` 与 `abi=1` 不变；重定位白名单不变。
   - `.act.meta`（UTF-8 JSON 无 BOM 无结尾 NUL、`2..2048` 字节、字段表与长度约束）与 `.act.icon`（40×40 1-bit、MSB 左、5 字节/行共 200B）规范；两节均为 `SHT_PROGBITS`、无 `SHF_ALLOC`（无 `A` flag）、`sh_addr=0`、不进 `PT_LOAD`、加载器只映射 `PT_LOAD` 所以运行契约不变。
   - 裸 ELF 分级兼容说明：可从文件管理/`elfrun` 二次确认运行（元数据坏只提示不阻塞机器码预检，但绝不展示脏字符串）；管理器显示“未封装/元数据不全/元数据损坏”，可运行或删除；**导入安装与商店安装强制 meta+icon 齐全合法、abi 匹配、ELF 预检通过**。
   - 标准可复制打包命令代码块（含交叉 gcc 编译、strip、`objcopy --add-section ... --set-section-flags ...`、`readelf -S` 验证，说明 objcopy 注入避开 `--gc-sections` 与链接脚本改动）：
     ```bash
     xtensa-esp32s3-elf-objcopy \
       --add-section .act.meta=meta.json --set-section-flags .act.meta=contents,readonly,noload \
       --add-section .act.icon=icon.bin --set-section-flags .act.icon=contents,readonly,noload \
       module.stripped.elf hello_demo.elf
     ```
   - 应用管理器用法：Launcher「应用」（slot 20，21 个桌面入口第 3 页）与「设置 → 应用管理」（原 case 14）入口；列表/详情 40×40 内嵌图标；运行统一跳 `elfrun` 二次确认（`IR_RUN_ELF`），SD 导入复用文件选择 `IA_PICK_FILE`（`IR_PICK_ELF`），卸载二次确认、`.part→.bak` 同目录备份回滚、`APP_PKG_MAX=32` 独立扫描不受 16 槽 `.bin` 挤占、卸载不删来源原始文件。
   - 商店构建步骤与命令：
     ```bash
     python3 tools/build_store.py                 # 从 store_src/ 编译、strip、注入并生成 store/index.json 与包
     python3 tools/build_store.py --check         # 纯 Python 只读自检，无需 Xtensa objcopy
     python3 tools/build_store.py --inject in.elf --meta meta.json --icon icon.bin -o out.elf
     ```
   - 商店与 gitproxy：默认仓库 `fzsz-mrjiang32/activitized-esp32`、`ref=main`、仓库内路径 `store/index.json` 与 `store/packages/<id>.elf`；出厂默认代理 `https://gh-proxy.com/`，备用 `https://ghproxy.net/`，可一键切 GitHub 直连或自定义前缀；自定义前缀**只填 `https://代理域名/`（不带完整仓库文件 URL）**，客户端拼成 `https://gh-proxy.com/https://raw.githubusercontent.com/...`；`owner/repo/ref` 自定义与填 commit SHA 避开 CDN 旧缓存；`size`（默认 ≤512KB）、`sha256`、内嵌 `id/version/name` 与 `abi` 强制核对；明确 `gh-proxy.com`/`ghproxy.net` 曾在编写环境 curl 200，第三方代理可用性/限流/缓存不保证，`ghfast.top` 本次未连通不作默认。
   - 测试与构建命令代码块（反向断言必须能搜到）：
     ```bash
     python3 tests/test_elf_loader.py
     python3 tools/build_store.py --check
     python3 tests/run_all.py                     # 全量 11 组测试（需 Xtensa 工具链与 qemu-xtensa，缺失会明确失败）
     python3 -m platformio run -e esp32s3         # 或环境内 pio run -e esp32s3
     ```
   - 真实限制与信任边界（独立小节）：无 MMU 只运行可信来源模块；执行完即 `elfUnload` 释放不驻留、不伪造原生 `App*`；`index.json` 无数字签名时 SHA-256 防传输损坏/单包替换/缓存不一致而不防索引+包一起被换（Ed25519 签名列后续计划）；TLS 沿用固件 `setInsecure()`；代理挂了就切直连或换备用前缀。

#### 去 AI 味自动检查（`tests/test_readme_style.py`）

扫描对象为根目录 `README.md`（实现时 T5 同时把 README 旧段落里密集的 `**` 加粗减少，保证任意自然段口径都通过）：

1. 预处理：按 ``` 围栏切出 fenced code block（命令/JSON 代码块内的字符不参与散文排版计数，但禁用词若出现在代码块注释中也顺手保持 0 命中更省心）；正文文本做检查。
2. 禁用词表（裸子串直接判违规，当前 README 这些词均已为 0 或只有少量需清理项）：
   `无缝`、`赋能`、`强大`、`总而言之`、`值得注意的是`、`旨在`、`致力于`、`打造`、`助力`、`极大地`、`众所周知`、`值得一提的是`、`不仅`、`随着`（直接全禁比 PRD 的“与而且连用/开头套话”更严，保证不会擦边）、正则 `不是[^。\n]{1,30}，?而是`。
3. 排版限制：
   - `——`（U+2014 双连）出现次数必须为 0（当前 README 已为 0，防新加段落引入）。
   - emoji 区间字符必须为 0：`0x1F300 <= cp <= 0x1FAFF` 或 `0x2600 <= cp <= 0x27BF`（含 `✅` U+2705、`🚀` 等）。
   - 自然段加粗：跳过代码块后按空行分段（标准 Markdown 自然段定义），对每个非表格分隔行段落断言 `paragraph.count("**") <= 4`（即最多 2 对加粗）且 `count("**") % 2 == 0`；同时断言**每一非代码非表格普通文本行**的 `**` 数也 `<=4`（双口径都过，消除“列表整块算一个自然段”的歧义）。表格行本身建议尽量不用 `**` 或用反引号替代，确保表格行也不超标。
4. 正向反向内容断言（防靠删光内容过文风测试）必须包含的子串：
   `.act.meta`、`.act.icon`、`objcopy --add-section`、`200`、`store/index.json`、`tools/build_store.py`、`--check`、`sha256`、`gh-proxy.com`、`ghproxy.net`、`gitproxy`、`appmgr`、`IR_PICK_ELF`（或 `IA_PICK_FILE` 导入说明；测试断言 `IA_PICK_FILE in text or "IR_PICK_ELF" in text` 更贴合 PRD 用词）、`python3 tests/run_all.py`、`python3 tools/build_store.py`、`"使用密码登录"` 或 `"显式"` 且包含 `"不回退"` 与 `"6 位数字"`/`"留空直连"` 关键词、`无 MMU`、`act_module_entry`。

## 9. Task Dependency Graph

```mermaid
graph TD
  T1[T1 基础设施 Intent/elf_format/App注册与配置]
  T2[T2 纯逻辑核心 act_meta/store_proto/auth_policy + 认证UI与扫描 + 单测]
  T3[T3 build_store.py 打包脚本 store_src 与真实 store 包 + 构建测试]
  T4[T4 appmgr Activity store_net 适配 elfrun/apps_net 收口 + Intent路由测试]
  T5[T5 QEMU/POSIX 集成 反模式库与合规扫描 README与run_all收口]
  T1 --> T2
  T1 --> T3
  T1 --> T4
  T2 --> T4
  T2 --> T5
  T3 --> T5
  T4 --> T5
```

依赖与并行度说明：
- 只有 T1 是全员共同前置；T2 与 T3 可完全并行；T4 与 T2 的唯一接口接触面是本文第 3 节已经**逐字定死签名**的 `act_meta.h`/`store_proto.h`/`module_elf.h`，工程师可按单串行 T1→T2→T4 或并行按契约写头文件后合入，不存在 5 级长链。
- `tests/run_all.py` 只由 T5 在最后一次性把各任务已写好并可独立运行的测试函数挂入，避免每个任务互相覆盖注册表。
- T5 若发现前序业务 bug 应回到对应模块修复该模块源文件（不得修改 T2/T3/T4 测试文件的断言语义来凑绿；若只是测试装配 bug 由 T5 在自己持有的 `test_ext_integration.py`/`test_antipatterns.py` 内修）。

---

## 附录 A：PRD 第 11 节 14 条量化验收标准 → 本设计落点映射

| 验收 # | PRD 客观验收点 | 本设计对应实现与测试入口 |
|---|---|---|
| 1 | 固件编译 `pio run -e esp32s3` rc=0 | T4 完成后无 `appMgrApp` 悬空符号；T5 用 `python3 -m platformio run -e esp32s3`（本机已验证 PlatformIO 6.2.0 可用）验收 |
| 2 | `python3 tests/run_all.py` rc=0 全 `[PASS]` 含新组无静默 skip | 8.4 节固定 11 组（原 9 组全保留 + 2 新组），工具链/QEMU 缺失抛异常非零 |
| 3 | 既有静态/Intent 断言零删改；布局字面量、`IC_COUNT==42` 保留 | T1/T2/T4 文件修改白名单；T4 仅向 `test_intent.py` 禁用元组追加符号；T2 保留 remote 字面量与 CFG 公式；`ui.h` 不动 |
| 4 | 认证矩阵 SSH ≥12 / ADB ≥8，KEY 坏私钥 REJECT 非密码，公钥被拒密码 connect 0 次，非法配对码网络调用 0 次 | `auth_policy` 纯函数 + `core_unit_main.cpp` 16 组布尔穷举与计数桩；`apps_remote.cpp` `PH_CONNECTING` 分支源码契约断言 |
| 5 | meta ≥30 例 + 全前缀截断 + ≥2000 变异 ASan/UBSan 0 崩 | `test_ext_unit.py` 编译 `-fsanitize=address,undefined`（已实测沙箱可运行 rc=0）运行 `actMetaParse` |
| 6 | 索引 ≥12、URL ≥15、`storeBuildUrl` 两内置代理与直连幂等、注入全拒 | `core_unit_main.cpp` 索引/URL 套件 + `store_proto.cpp` `storeBuildUrl` 幂等与 https 自检 |
| 7 | SHA-256 FIPS 向量（含百万 a 流式）与 `hashlib` 一致；截断/超长 1B、翻 1 bit 全拒 | 直接链接生产 `ssh_crypto.cpp`；C++ 输出 hex 由 Python `hashlib` 交叉比对固定期望值；POSIX 商店故障矩阵 #11/#12/#13 验证安装全拒 |
| 8 | QEMU 注入后节 PROGBITS 无 A 不在 PT_LOAD，加载执行返回预期，解析字段与 200B 图标一致 | T3 `--inject` 显式 `set-section-flags` + T5 `qemu_meta_elf_main.cpp` 在 QEMU 同进程跑 `elfLoad/elfCallEntry` 与 `actMetaParse` |
| 9 | 文件事务导入/更新/三类故障注入/卸载/自路径幂等后 `.part/.bak==0` 且旧哈希不变 | `store_proto` 统一 `PkgFs` 事务与回滚；T5 `posix_vfs_main.cpp` 在真实 `mkdtemp` 目录跑全分支故障注入 |
| 10 | 商店 ≥14 类异常 100% 拒绝、坏索引包请求 0、坏更新旧哈希不变、0 残留 | 8.4/T5 实现要点列出 **22 类场景**（含 PRD a~j 全部子项），假下载器记录请求 URL 与次数逐场景断言 |
| 11 | `build_store.py --check` 无 xtensa 工具链 PATH 也 rc=0；篡改包 1B 或 sha/size 非零 | T3 `--check` 纯 Python `struct/json/hashlib` 不 subprocess 任何二进制；`test_store_build.py` 清空环境变量与工具链 PATH 验证并做篡改测试 |
| 12 | FakeManager 覆盖导入成功/取消/运行回传/栈满失败；源码契约 onIntent/onResult 非空、不直调 Run、无耦合全局 | T4 `test_appmgr_intent.py` 5 组路由场景 + 源码契约扫描；T4 扩充 `test_intent.py` 禁用名元组 |
| 13 | 编译反例非零含 `static_assert`、正对照 0；每个 source 样本命中声明 `rule_id`；坏策略 mutant 全判 fail；生产 src/include 0 违规；`docs/antipatterns.md` AP-01..AP-12（本设计扩到 AP-14） | `test_antipatterns.py` + `compliance.py` 双视图精确规则表 + 6 对编译样本 host/Xtensa `-fsyntax-only` + `core_unit_main` mutant 自证模式 |
| 14 | README 文风（禁词 0、emoji 0、`——` 0、段落加粗 ≤2 对）且关键命令与规则齐全 | T5 `README.md` 清理与 `test_readme_style.py` 代码块外双口径段落加粗检查 + 正向关键词/命令反向断言 |

## 附录 B：工程师开工前 60 秒速查卡

1. **路径**：`PkgFs`/核心函数传 `/.act.data/modules/...`（应用层）；只有 POSIX `open/opendir/rename/unlink/stat` 前在 `store_net.cpp`/`module_elf.cpp` 加一次 `/sdcard` 前缀（防重复加）。
2. **两个新 Intent 调用固定写法**（写单行、检查返回值）：
   ```cpp
   bool okStart = mgr.startActivity(Intent(IA_PICK_FILE, "files", String(), ".elf"), IR_PICK_ELF);
   bool okRun   = mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgPath, String(entry.id)), IR_RUN_ELF);
   ```
3. **`elfrun` 回传 `data` 语义**：非空 = 已执行的结果摘要（成功/失败都算已执行，失败摘要也放 `data` 并把 `ok` 设为 false）；空串 = 未执行取消。
4. **绝不改的常量和字面量**：`ACT_MODULE_MAX=16`、`IC_COUNT=42`、`IntentAction` 值、`ACT_MODULE_API_VERSION=1u`、`uiTabs(c, modes, 3, (int)mode)`、`s->panel.add(s->connectBtn)`、`adbPushRemoteBtn`。
5. **认证三条铁律**：`authMethod` 唯一决定方式；取消/新钥加载失败绝不改原 `keyPath/authMethod/key`；`connectWithKey` 失败后绝不调 `ssh.connect`。
6. **测试纪律**：不改旧测试断言凑绿；不在 `src/` 放测试 main 或 mutant；不用 `http://` 测生产下载器；缺工具链/QEMU 明确 fail 不 skip；提交前跑 `python3 tools/build_store.py --check`、`python3 tests/run_all.py`、`python3 -m platformio run -e esp32s3`。
