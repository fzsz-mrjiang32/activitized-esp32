# Activitized ePaper

运行在 Waveshare ESP32-S3-Touch-ePaper-1.54 (V2)（200×200 黑白墨水屏、FT6336 触摸、BOOT/PWR 双按键、ES8311 音频、SD_MMC）上的轻量微系统。开机全刷建立基线，日常局刷约 0.3s；关机走完整全刷波形并等 BUSY 完成再断电。

## 功能概览

- 桌面与输入：3×3 分页 Launcher，共 19 个内置入口（含「应用」管理器），分 3 页排布（9/9/1）；已安装的外置 ELF 驻留应用（秒表、计算器等）追加在同一分页流之后，内嵌 40×40 图标与 `.act.meta` 名称。软键盘为 4×3 布局（左 3×3 内容键加右列大小写/数字、OK、删除），支持中文拼音整页翻页候选与右上角语音输入。中文字库 8363 字形，覆盖简体中文、西里尔、日文假名与 JIS 一级汉字、拉丁扩展。
- 网络与图标：网络请求统一走 HTTPS，带 RAM + SD 持久化 TTL 缓存（`/cache/`），重启后仍可命中。图标来自 Tabler Icons (MIT)，运行时优先从 HTTPS 拉取 `icons.bin` 并缓存到 SD，断网退回同批 SVG 生成的内置点阵，不做手绘图标。界面遵循 Material Design 3 的 8px 网格与 1px 分隔线。
- GitHub 与邮件：GitHub 触底自动翻页（最多 9 页 / 180 条），支持详情查看与 PAT Token 登录；配置、分页状态与事件缓存放 SD（`/github.txt`、`/github_state.txt`、`/github_cache.txt`）。IMAP 邮件配置与缓存落在 `/mail.txt`、`/mail_hdr.txt`、`/mail_body_*.txt`。
- WiFi：多个网络凭据存 `/wifi.txt`，断线按序轮连，可在「已保存网络」子页查看、直连或删除，兼容旧版单条 NVS 迁移。
- 音乐：支持网易云、Deezer、Spotify Web API，搜索分页、专辑/歌手浏览、歌词（LRCLIB 优先、网易云兜底）、收藏与历史落 SD、下载到 SD（带音频头校验与版权提示）。
- AI 与语音：OpenAI 兼容 Chat Completions 接口（默认 DeepSeek，URL/Key/模型可改）；语音输入用 ES8311 麦克风录 16kHz WAV，上传 Whisper 兼容接口转写。
- 远程：SSH / ADB / NC 三合一，共用终端视图与软键盘，细节见下节。
- 系统与本地：电量 OCV 曲线加 EMA 滤波、深度睡眠与 PWR 唤醒、定时关机、60s 无操作屏保，以及 TOTP、天气、GitHub 动态、邮件、笔记、阅读、文件管理和「应用」管理器（计算器与秒表已外置为 ELF 驻留应用，见下文）。

## 按键说明

| 按键 | 常规列表 / 翻页 | 控件页面（设置等） | 软键盘输入 |
|---|---|---|---|
| BOOT 单击 | 上一页 / 上移 | 上一控件 | 切换字符集 |
| BOOT 双击 | 返回 | 返回 | 关闭键盘 |
| BOOT 长按 | — | — | 提交 / 发送 |
| PWR 单击 | 下一页 / 下移 | 下一控件 | 呼出编辑菜单 |
| PWR 双击 | 确定 / 打开 | 确定 | 中文候选整页翻页 |
| PWR 长按 1.5s | 关机 | 关机 | 关机 |

功能页特化按键（方向均遵循 BOOT=上、PWR=下 全局约定）：

- 对时 sync（BOOT=立即同步）、天气 weather（BOOT=刷新）
- music 播放页（BOOT=音量−5、PWR=+5）
- remote 终端（BOOT/PWR=上下滚动、BOOT 长按=Ctrl-C）
- touchcal（校准完成 BOOT=退出）
- auth 令牌页（BOOT 上一个 · PWR 下一个 · 2xBOOT 返回）、阅读 reader（BOOT 单击：向上翻页 · PWR 短按：向下翻页）
- 计算器/秒表已外置：计算器（BOOT 单击=计算、PWR 单击=基本/科学页切换）、秒表（BOOT 单击=开始/暂停、点按重置）

电池冷启动时需按住 PWR 至芯片启动（GPIO17 完成供电自锁）再松手。更完整的操作说明见设备「关于」页。

## 远程（SSH / ADB / NC）

入口在 Launcher 第 3 页的「远程」。顶部切换 SSH、ADB、NC 模式，端口自动带入默认值（SSH 22 / ADB 5555 / NC 23）。

### SSH 显式认证方式

SSH 用 `authMethod`（NVS 键名 `"authMethod"`）显式记录当前生效方式，配置页有独立的「认证」行。点按后弹出「选择 SSH 登录方式」列表，共 4 项：

- `使用密码登录`：切到密码模式。即使 SD 私钥路径仍存在，本次也只走密码。
- `使用已选私钥`：切到私钥模式，前提是已选私钥已加载可用。
- `选择 SD 私钥`：进入文件选择页挑选 `id_ed25519`、`id_rsa`、`*.pem`、`*.key`。取消选择保留原私钥与认证方式；新私钥加载失败也保留原配置。
- `清除已选私钥`：第一次点按变为「再点一次确认清除」，第二次确认后才删掉已选私钥并改回密码登录。

认证标签实时显示当前生效方式。私钥模式绝不回退密码：公钥被拒时直接报「私钥认证失败」，不会偷偷改用密码重试。旧固件升级迁移时，若 NVS 里没有 `authMethod`（读到 `0xFF` 哨兵），按原 `keyPath` 是否非空推断一次后落盘。

只支持未加密的 OpenSSH Ed25519 与 RSA PKCS#1/PKCS#8 PEM，签名由 ESP32 PSA Crypto 完成，私钥内容不出设备。默认密钥在远程应用内选择（设置页只负责发起文件选择），SD 根目录的 `id_ed25519` 即默认候选；不另写 `/.act.data/ssh_key.txt` 之类的死配置文件。密码明文存 NVS。`ssh_crypto.cpp` 实现 `curve25519-sha256`、`aes128-ctr`、`hmac-sha2-256`、20s keepalive 与 28×12 `pty-req`；服务器主机密钥指纹只打印到串口，不做严格校验（类似 `StrictHostKeyChecking no`），不支持 vim/top 这类全屏光标程序。

### ADB 配对与直连

ADB 配对码为 6 位数字，或留空直连 5555 端口（对端已配对或无需配对时适用）。非空但不是 6 位数字（例如 5 位、7 位或夹字母/空格）会明确报错，且不发起配对也不发起连接；首尾空白会先 trim。输入合法 6 位码时先执行 pair，配对成功再连接。NC 为原始 TCP 会话。终端页点屏或 `2×PWR` 输入命令，`BOOT` 长按发 `Ctrl-C`，`BOOT` 双击断开。

## SD 卡文件（FAT32）

应用层路径以 `/` 开头，由固件映射到 SD 根目录，不要在应用层路径里再拼 `/sdcard`：

| 路径 | 用途 |
|---|---|
| `/totp.txt` | TOTP 密钥列表（`Issuer:Base32Secret` 或 `otpauth://totp/...`） |
| `/wifi.txt` | WiFi 凭据（`ssid\tpass` 逐行，最近连接优先） |
| `/cache/` | HTTPS 响应 TTL 缓存 |
| `/github.txt` / `/github_state.txt` / `/github_cache.txt` | GitHub Token 与离线缓存 |
| `/mail.txt` / `/mail_hdr.txt` / `/mail_body_*.txt` | IMAP 配置与邮件缓存 |
| `/readme.txt` / `/notes.txt` | 阅读器默认文本 / 笔记 |
| `/screensaver.bin` | 自定义屏保（200×200 1-bit，5000 字节） |
| `/icons.bin` | 网络图标包缓存（42×200 = 8400 字节） |
| `/.act.data/modules/<id>.elf` | 规范外置应用安装位置；同目录 `.part`/`.bak` 仅在事务期短暂存在 |
| `/.act.data/modules/` 之外目录的 `.elf` | 外部来源文件，导入安装与卸载都不会删除源文件 |
| `*.mp3` / `/music/...` | 本地音乐、歌单与收藏/历史文件 |
| `id_ed25519` / `id_rsa` / `*.pem` | SSH 私钥 |

商店源配置存在 NVS 的 `"store"` namespace，包含 `owner`、`repo`、`ref` 与 `proxy` 前缀。

## 构建与工具

```bash
cd ~/项目/activitized-esp32/activitized-esp32
python3 -m platformio run -e esp32s3 -j 8     # 或 ~/.platformio/penv/bin/pio run -e esp32s3 -j 8
```

`tools/` 辅助脚本：

- `png_to_array.py`：PNG 转 200×200 1-bit 数组或 `screensaver.bin`
- `gen_bmfont.py` / `gen_cnfont_ext.py` / `remap_pinyin.py`：生成与维护字体点阵及拼音索引
- `gen_icons.py`：从 Tabler Icons SVG 生成 `src/icons_data.cpp` 与 `icons.bin`
- `build_store.py`：编译/注入/自检外置应用商店包与 `store/index.json`

## 外置 ELF 应用与商店

固件支持在 `.bin` 资源模块（`kind=1` 仍只校验不执行）之外运行原生 `.elf` 模块，并提供打包、导入与在线商店安装。相关代码分三层：`src/elf_loader.cpp`（纯 C++17 机器码加载器）、`src/module_elf.cpp`（SD 扫描与文件封装）和 `src/apps_appmgr.cpp`（「应用」管理器 Activity）。

### 模块二进制与 ABI 契约

- 文件格式：小端 Xtensa ELF32 `ET_DYN`，重定位只放行 `R_XTENSA_NONE`、`R_XTENSA_GLOB_DAT`、`R_XTENSA_RELATIVE`，拒绝 `PT_INTERP` 与 `DT_NEEDED`。
- 入口符号：`act_module_entry`，签名为 `int32_t (const ActModuleApi* api, const char* arg, uint32_t arg_len)`，编译时 `abi` 字段须为 1 或 2（对应 `ACT_MODULE_API_VERSION` 当前为 2，v1 存量模块继续可运行）。
- 宿主接口：模块只能通过 `ActModuleApi` 函数表调用 `log_write`、`host_mix`、`arg_view` 等导出能力，不能有未定义外部符号。
- 加载与卸载：代码只分配内部可执行 RAM（`MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC`），不足即报错，不回退 PSRAM（PSRAM 不可执行取指）。执行返回后立即 `elfUnload` 释放内存，不驻留、不伪造原生 `App*`。

### `.act.meta` 与 `.act.icon` 内嵌节规范

打包文件在裸 ELF 上多带两个非加载节：

| 节名 | 内容与大小约束 |
|---|---|
| `.act.meta` | UTF-8 JSON 对象，无 BOM、无结尾 NUL，2..2048 字节；必填 `format_version=1`、`id`、`name`、`version`、`abi`（须为 1..`ACT_MODULE_API_VERSION`，当前为 2）；`entry` 缺省 `act_module_entry`，`icon` 缺省 `"inline:.act.icon"`，`author`/`description` 可选 |
| `.act.icon` | 恰好 200 字节，40×40 1-bit 位图，MSB 在左，每行 5 字节 |

字段长度上限：`id` 2..32 字符，只允许小写字母、数字和下划线（`[a-z0-9_]`，不含连字符），`name` ≤64，`version` ≤32，`author` ≤64，`description` ≤256。两节都必须是 `SHT_PROGBITS`，不带 `SHF_ALLOC`（readelf 里无 `A` flag），`sh_addr=0`，且不落在任何 `PT_LOAD` 段内。加载器只映射 `PT_LOAD`，所以注入这两节不改变机器码的加载与执行契约，普通 `strip --strip-debug` 也不会删掉它们。

分级兼容规则：裸 ELF（没有内嵌节）或元数据不全的 ELF 仍可在文件管理器或「应用」详情页跳 `elfrun` 二次确认运行；元数据损坏时只提示、按未封装处理，绝不展示未校验字符串。商店安装与本地导入安装则严格得多：必须 `elfModuleInspectFile` 预检通过，`.act.meta` 与 `.act.icon` 都齐全合法，`abi` 匹配，且包内 `id`、`version`、`name` 与索引逐项一致。

### 手工打包命令

日常直接用脚本（见下节），也可以手工交叉编译后用 `objcopy` 注入。`objcopy --add-section` 在链接之后加节，配合 `--set-section-flags` 指定只读非加载属性，避开了 `--gc-sections` 把未引用数据回收掉的问题，也不用改链接脚本：

```bash
xtensa-esp32s3-elf-gcc -nostdlib -nostartfiles -fPIC -O2 \
  -Iinclude -c module.c -o module.o
xtensa-esp32s3-elf-gcc -shared -nostdlib -Wl,--gc-sections \
  -Wl,-e,act_module_entry module.o -o module.elf -lgcc
xtensa-esp32s3-elf-strip --strip-debug --remove-section=.comment module.elf
xtensa-esp32s3-elf-objcopy \
  --add-section .act.meta=meta.json --set-section-flags .act.meta=contents,readonly,noload \
  --add-section .act.icon=icon.bin --set-section-flags .act.icon=contents,readonly,noload \
  module.elf hello_demo.elf
xtensa-esp32s3-elf-readelf -W -S hello_demo.elf    # 确认两节为 PROGBITS 且无 A 标志
```

`icon.bin` 是 200 字节的原始位图。`examples/elf_module/build.sh` 默认产出打包版 `hello.elf`，加 `--bare` 则只产出裸 ELF 供对比。

### 外置驻留应用（elfapp）交互说明

`abi` 为 2 且导出 `act_app_create/act_app_draw/act_app_event/act_app_destroy` 的包是驻留应用（本轮：秒表、计算器）。在 Launcher 或 appmgr 安装后，外置条目直接出现在桌面分页（内嵌 40×40 图标与名称），点击经 `Intent(IA_OPEN, "elfapp", 包路径)` 进入驻留宿主 Activity：

- 进入时同步加载 ELF 并调 `act_module_entry` + `act_app_create`；同一时刻仅栈顶 1 个 ELF 驻留（内部可执行 RAM 有限，多实例不预留），重复启动明确提示。
- 事件由宿主翻译为 v2 C ABI 数值事件码（TAP/SWIPE/KEY/KEY2/KEY_LONG/CONFIRM/BACK/LONG_TAP/TICK）；TICK 用 dx/dy 复用承载 `millis()` 低 32 位，节拍由包内 `act_app_tick_ms()` 声明（缺省 0 = 不转发）。模块侧解析时间必须经 `(uint16_t)` 中转拼接（`((uint32_t)(uint16_t)ev->dy << 16) | (uint16_t)ev->dx`），禁止直接 `(uint32_t)ev->dy` 符号扩展。
- 绘制经 `draw_pixel/draw_fill_rect/draw_rect/draw_text/text_width` 完成，文本 UTF-8 由宿主 BMFont/CNFont 渲染；软键盘默认由宿主提供（`kb_open` 受理后事件由键盘接管，提交/取消各回传一次 TEXT 事件）。
- BACK 未消费走默认 `finish`；退出即 `act_app_destroy` + `elfUnload`，内部可执行块计数归零（泄漏断言）。
- abi=1 一次性模块误入 elfapp 会明确提示「该模块不是驻留应用」，引导到「应用 → 全部ELF」二次确认运行。

### 「应用」管理器（appmgr）用法

应用标识为 `appmgr`（label「应用」），有两个入口：Launcher 第 3 页的「应用」图标（slot 20），以及「设置」列表末项「应用管理」（设置 `case 14`）。列表页独立扫描 `/.act.data/modules/` 下的 `.elf` 文件，`APP_PKG_MAX=32`，不会与原有 16 槽 `.bin` 模块争位置；`.elf.part`、`.elf.bak` 与 `.bin` 都不会被当成已安装应用。详情页显示 40×40 内嵌图标和版本信息。

- 运行：统一通过 `Intent(IA_OPEN, "elfrun", path, id)` 跳转到 `elfrun` 确认页，用 `IR_RUN_ELF` 请求结果；确认执行后把摘要回传给 `appmgr` 显示，未执行取消时显示未执行提示。管理器自身从不直接调 `elfModuleRunFile`。
- 导入 SD 包：通过 `Intent(IA_PICK_FILE, "files", String(), ".elf")` 打开文件选择器，用 `IR_PICK_ELF` 收结果。安装走 `.part` 写盘 → 校验 → 改名 `.elf` 提交流程，已有旧包先改名 `.bak` 备份，提交失败回滚旧包并清理 `.part`。源文件保留。
- 卸载：二次确认后删除模块目录里的目标文件，外部目录里的原始 `.elf` 不受影响。
- 崩溃恢复：扫描时会清理孤儿 `.part` 与多余 `.bak`，发现无正式包的 `.bak` 则先恢复为正式包。

### 构建商店与 gitproxy 源设置

仓库自带两个示例源与已打好的包：

- `store_src/hello_demo/`：id `hello_demo`，演示参数读取与 `host_mix`
- `store_src/mix_echo/`：id `mix_echo`，演示 `.data`/`.bss` 全局状态
- `store_src/stopwatch/`：id `stopwatch`，秒表驻留 ELF App（abi=2，原内置版外置化）
- `store_src/calc/`：id `calc`，计算器驻留 ELF App（abi=2，自带最小数学套件）

内置计算器与秒表已从固件移除（`xtensa-esp32s3-elf-size` 口径合计约 10.2 KB text+rodata+data，见 `store_src/` 对照编译）；未安装对应外置包时桌面不再有这两个入口，属预期降级，商店一键安装即可找回。`python3 tools/build_store.py --check` 现在核对 4 个包（hello_demo、mix_echo、stopwatch、calc）。

常用命令：

```bash
python3 tools/build_store.py                 # 从 store_src/ 编译、strip、注入并生成 store/index.json 与包
python3 tools/build_store.py --check         # 纯 Python 只读自检，不需要 Xtensa objcopy 或 gcc
python3 tools/build_store.py --inject in.elf --meta meta.json --icon icon.bin -o out.elf
python3 tools/build_store.py --pkgs in_dir/  # 收集目录里的打包 .elf 并生成索引
```

`--inject` 默认拒绝给已有同名节的 ELF 叠第二节（重复封装需显式加 `--force-reinject`）。`--check` 只用 Python 标准库核对索引字段、包大小、`sha256`、内嵌五字段与节属性，也会抓出孤儿 `.elf` 或缺失包。

商店默认源为 GitHub 仓库 `fzsz-mrjiang32/activitized-esp32`、`ref=main`，索引在 `store/index.json`，包在 `store/packages/<id>.elf`。`index.json` 单个最大 32KB、最多 64 个条目；单个包默认上限 `STORE_MAX_PKG_BYTES = 524288`（512KB）。

在线拉取走 gitproxy 前缀拼接规则：客户端先把仓库文件地址拼成 `https://raw.githubusercontent.com/<owner>/<repo>/<ref>/store/...` 原始地址，再拼到代理前缀后面。出厂默认代理是 `https://gh-proxy.com/`，备用是 `https://ghproxy.net/`。在「应用」→「源设置」里可一键切到备用代理、清空前缀走 GitHub 直连，或自定义前缀。

自定义前缀只填 `https://代理域名/`（只到域名/路径前缀，不要带完整仓库文件 URL，也不要带 `?`、`#` 或 `..`），例如填 `https://gh-proxy.com/` 后最终请求 `https://gh-proxy.com/https://raw.githubusercontent.com/...`。已经带同一前缀的 URL 不会重复叠加（幂等）。如果分支默认源缓存太旧，可以把 `ref` 改成具体 commit SHA 绕过 CDN 旧缓存。`owner`/`repo`/`ref` 都只接受受限字符集。HTTP 下载只允许 `https://`，手动跟随最多 3 跳重定向且每一跳都必须是 HTTPS 或站内绝对路径，整次下载 20s 预算，非 HTTP 200 一律拒绝。

代理可达性方面：`gh-proxy.com` 和 `ghproxy.net` 在本次编写环境 curl 返回 200，但第三方代理的限流、缓存延迟与长期可用性不保证；`ghfast.top` 本次未连通，未设为默认。代理挂了就切直连或换备用前缀。

### 测试与验证命令

```bash
python3 tests/test_elf_loader.py
python3 tools/build_store.py --check
python3 tests/test_ext_unit.py
python3 tests/test_ext_integration.py
python3 tests/test_antipatterns.py
python3 tests/run_all.py                     # 全量 13 组测试（需 Xtensa 工具链与 qemu-xtensa，缺失会明确失败）
python3 -m platformio run -e esp32s3         # 或环境内 pio run -e esp32s3
```

测试不静默 skip：找不到 Xtensa 交叉工具链或 `qemu-xtensa` 时测试直接抛异常失败。`run_all.py` 的全量 13 组包含原有 9 组、纯核心 x86 ASan/UBSan 与 QEMU 双跑单测（含 mutant 反证与 `build_store` 自检）、QEMU 注入包真实执行 + POSIX 事务故障矩阵、`appmgr` Intent 路由、14 类反模式双向扫描、README 文风检查，以及 ELF App 驻留集成与 ABI v2 兼容矩阵（第 12 组）与 SoftF 软浮点对照 fuzz（第 13 组，QA harness 固化：四则/近相消/解析/超越/格式化对照与 B1-B4 回归）。

### 信任边界与已知限制

- ESP32-S3 无 MMU（无内存管理单元），原生模块与固件跑在同一地址空间。重定位白名单、符号白名单和内存页权限只是加载期防线，挡不住恶意机器码直接读写外设或内存。只运行你自己编译或完全可信来源的模块。
- 商店传输默认 `setInsecure()`（与固件其它 HTTPS 请求一致），不做 TLS 证书链校验。`sha256` 校验能防传输损坏、单包被改和缓存不一致，但 `index.json` 目前没有数字签名，若索引和包在仓库或代理侧一起被换掉，`sha256` 防不住。Ed25519 包签名在后续计划里。
- 主机密钥指纹只打印不校验、密码明文存 NVS，只适合可信网络与可信设备环境。
- 真机 FATFS 的 rename 语义、WiFi 下 HTTPS 代理连通性以真机实测为准；桌面集成测试在 Linux POSIX 与 QEMU 上验证逻辑和加载执行。
