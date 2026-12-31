# 内置 App 合规审计报告（legacy-app-audit）

- 审计对象：`src/apps_launcher/files/music/github(mail)/social/remote/ai/vpn/weather/cal/calc/stopwatch/auth/touchcal/wifi(net)/sync/settings/about/power/appmgr/elf_runner` 全部内置 App
- 审计方式：逐文件细读 + 全仓 grep 核实（`mgr.startActivity/finish/pop` 全部调用点、`draw` 副作用、跨文件共享函数调用方、README 按键表）
- 合规模型：Intent 边界 / 显式状态无静默 / 按键约定一致 / draw 纯绘制 / BACK 语义 / onIntent-onResult 契约
- 结论：**不改动任何代码**，以下为可执行违规清单。

---

## §1 结论摘要

| 严重度 | 数量 |
|---|---|
| 阻断 | 2 |
| 高 | 3 |
| 中 | 6 |
| 低 | 8 |
| **合计** | **19** |

整体面较好：所有 App 的 `draw()` 均为纯绘制（无网络/SD 写/执行副作用）；BACK 语义全部正确（App 先消费弹层/子页，不消费则由 manager 统一 `finish`，无吞 BACK 困死）；`s_hdr*`（mail）、`s_page`（launcher）、`s_pickFilter`（files）等文件级 static 均只被本 App 函数族读写，**合规**；`settings/remote/appmgr` 的 `onResult` 均先核对 `requestCode`，**合规**。

主要问题集中在两类：
1. **配置 setter 静默失效**（spotify / aicfg / asrcfg 三个 Intent 子页调用的 `spotifyTokenSet` / `aiConfigSet` / `asrConfigSet` 全是无操作 stub，用户输入被静默丢弃）——与本轮"密码/私钥"案例同类，阻断级。
2. **`startActivity` 返回值未检查**（settings 6 处、files 2 处、launcher 1 处）——违反 Intent 边界约定第 1 条。

---

## §2 违规清单

类型编号对应合规模型：1=Intent 边界，2=显式状态/无静默，3=按键约定，4=draw 纯绘制，5=BACK 语义，6=onIntent/onResult 契约。

### 阻断

| # | 位置 | 类型 | 证据（一句话） | 建议修法（最小变更） |
|---|---|---|---|---|
| A1 | `apps_music.cpp:1376-1377` + `online.cpp:44-47` | 2 | Spotify 配置页提交后调用 `spotifyTokenSet(v)` 并 `finish(ok=true)`，但 `spotifyTokenSet` 是 `(void)token;` 空实现；`spotifyTokenGet()`（online.cpp:37）只读 SD `/.act.data/spotify.txt`，用户填写的 Token 被静默丢弃且 UI 谎报"已保存" | `spotifyTokenSet` 改为写 `actPath("spotify.txt")`（参照 `ghSaveCfg` 写法），或删除 spotify 配置页并在 music 源切换处提示"需手动写卡内 spotify.txt" |
| A2 | `apps_ai.cpp:163-164` + `ai.cpp:41-44`、`voice_input.cpp:43-46` | 2 | aicfg/asrcfg 页 `cfgSave()` 调用的 `aiConfigSet`/`asrConfigSet` 均为 `(void)cfg;` 空实现；配置页编辑 URL/Key/模型后看似保存成功，重进页面即回退为 SD 卡旧值，全部输入静默丢失 | 与 A1 同型：让 setter 真写 `actPath("ai.txt")`（KEY=/URL=/MODEL= 格式，`aiConfigGet` 已兼容解析），或将 aicfg/asrcfg 页改为只读展示并注明"请在卡内 ai.txt 编辑" |

### 高

| # | 位置 | 类型 | 证据 | 建议修法 |
|---|---|---|---|---|
| H1 | `apps_net.cpp:300-301` | 2 | WiFi 列表点已保存 SSID 时 `netSavedHas(it.ssid,&savedP)` 命中即静默用旧密码直连，无"将使用已保存密码"提示，也无重新输入密码入口（覆盖旧凭据必须先去"已保存网络"删除） | 命中已保存凭据时先弹提示行"使用已保存密码，长按可重新输入"或在 `wifiDrawList` 已保存圆点旁加"自动连接"说明；至少在连接页显示"凭据来源：已保存" |
| H2 | `apps_net.cpp:510,511,514,522,557,570` | 1 | settings `setActivate` 六处 `mgr.startActivity(...)` 未检查返回值（对照 case 14 :593 已检查）；页面栈满时点击静默无效且 `s->msg` 已被清空，无任何反馈 | 仿照 :593 统一改为 `if (!mgr.startActivity(...)) s->msg = "无法打开xxx";` |
| H3 | `apps_files.cpp:217,220` | 1 | `filesSendIntent` 中"发送到音乐"(IA_PLAY)与"发送意图/编辑"(IA_EDIT)两处 `mgr.startActivity` 未检查返回值，栈满时点按静默无反应 | 加返回值检查，失败时 `s->hint = "无法打开目标应用";`（同文件 :148/:162/:214 已有先例） |

### 中

| # | 位置 | 类型 | 证据 | 建议修法 |
|---|---|---|---|---|
| M1 | `apps_launcher.cpp:79` | 1 | launcher 点图标 `mgr.startActivity(Intent(IA_OPEN, d.name))` 未检查返回值；栈满时点按静默无效 | 检查返回值，失败时给出顶部提示（launcher 无 hint 通道，可临时复用页码区域画提示） |
| M2 | `apps_cal.cpp:51,57` | 1 | touchcal 完成后用 `mgr.pop()` 退出，绕过 `finish(IntentResult())` 的 onResult 契约 | 改为 `mgr.finish(IntentResult())`（父页 settings 无需数据，`IntentResult()` 默认取消语义即可） |
| M3 | `apps_social.cpp:1288` | 2 | 邮件端口输入非法值时 `(p>=1&&p<=65535)?p:993` 静默改成 993，无报错——"静默改成另一条路径"典型 | 非法端口不保存并 `s->err`/提示"端口须为 1-65535" |
| M4 | `apps_net.cpp:645-650` | 6 | `setOnResult` 把选中的密钥路径写入 `/.act.data/ssh_key.txt` 并注释"供远程 Activity 读取"，但全仓 grep 无任何读取方（remote 实际经 `IntentResult` + NVS `remote/key`），属死配置 + 注释误导 | 二选一：让 `rmLoad` 兜底读取 ssh_key.txt 使注释成立；或删除该写入并改为提示"默认密钥由远程应用内选择" |
| M5 | `apps_auth.cpp:191` | 3 | 令牌页应用内提示"BOOT 下一个"与代码相反（:211 `KEY` 时 `delta=n-1` 即上一个，符合全局约定，文案错） | 文案改为"BOOT 上一个 · PWR 下一个" |
| M6 | `apps_files.cpp:493-495` | 3 | reader 内置帮助文案"BOOT 单击：向下翻页 · PWR 短按：向上翻页"与全局约定及代码（:545-546 BOOT=上）相反 | 文案改为"BOOT 单击：向上翻页 · PWR 短按：向下翻页" |

### 低

| # | 位置 | 类型 | 证据 | 建议修法 |
|---|---|---|---|---|
| L1 | `apps_net.cpp:207` | 2 | 手动输入 SSID 提交为空时静默返回列表，无提示 | 空 SSID 时 `s->notice2`/提示"网络名称不能为空" |
| L2 | `apps_remote.cpp:505-507,734` | 2 | SSH/ADB 端口输入非法值静默保留旧值，无报错 | 提示"端口须为 1-65535，已保留原值" |
| L3 | `apps_remote.cpp:502,509` | 2 | host/user 提交为空时静默保留旧值（:510 pass 允许清空，行为不一致） | 空输入统一报错或统一允许清空并提示 |
| L4 | `apps_music.cpp:1076-1080` | 2 | 搜索关键词提交为空时静默关键盘、清 notice，无提示 | 空关键词提示"请输入关键词" |
| L5 | `apps_weather.cpp:325` | 2 | 城市名提交为空时静默忽略 | 空输入提示"城市名不能为空" |
| L6 | `apps_social.cpp:764` | 2 | GitHub 用户名提交为空时静默忽略（保留旧用户） | 空输入提示"用户名不能为空" |
| L7 | `apps_music.cpp:771-822` | 2 | 搜索结果页顶部只显示关键词与类别，不显示当前音源；切源后进入结果页用户无法确认走的是哪个源 | `drawSearch` 第二行类别按钮旁显示 `sourceName(s->source)` |
| L8 | `elf_runner.cpp:72-81` | 2 | `elfRunnerOnIntent` 收到非 `.elf` 的 `intent.data` 时静默回退到列表页，无提示 | data 非空但非 .elf 时在列表页 notice 显示"传入路径不是 .elf" |

### 合规确认（无需修复，记录在案）

- `apps_social.cpp:967-974` 的 `s_hdr*` 系列：仅被 mail* 函数族读写（github* 函数族零引用）→ 合规。
- `apps_launcher.cpp:14` `s_page`、`apps_files.cpp:43` `s_pickFilter`：仅本 App 函数族读写 → 合规。
- `apps_vpn.cpp:23-27` `g_nodes/g_nodeCount/g_selNode/g_vpnOn/g_testResult`：仅被 vpn App 函数族与同文件的 `VpnProxy::poll`（主循环轮询的系统服务）读写，非跨 App → 合规（见 §4）。
- 全部 19 个 `draw()`（含 appmgr 明确注释"纯绘制"）无 `httpGet/httpsGet/SD 写/modulesScan/elfModuleRun` 副作用；`musicDraw` 内 `musicGetInfo/musicGetDownloadInfo` 为只读查询 → 类型 4 零违规。
- BACK 语义全量通过：所有弹层（软键盘、remote 认证菜单、appmgr 商店菜单、files/gmail/github/wifi/elfrun 子页）BACK 均先关弹层；无 App 吞 BACK 导致无法退出 → 类型 5 零违规。
- `settings/remote/appmgr` 三处 `onResult` 均先核对 `requestCode`（apps_net.cpp:647、apps_remote.cpp:1001、apps_appmgr.cpp:529/556）→ 类型 6 主链路合规（唯一问题即 M4 的死写入）。
- `apps_appmgr.cpp` / `elf_runner.cpp`（本轮新写）：Intent 通信全部走 `IR_PICK_ELF/IR_RUN_ELF` 并检查 `startActivity` 返回值（:643/:648/:736），ELF 执行有二次确认且不自动运行，状态全在 Activity 实例内 → 未发现遗留违规。
- appmgr 商店下载/安装严格在 TICK 执行、draw 不拉网（apps_appmgr.cpp:212-213 注释与实现一致）。

---

## §3 功能页特化按键清单与文档缺口

README「按键说明」表（README.md:18-25）只覆盖常规列表/控件/软键盘三类，以下功能页特化按键**未在 README 按键表或应用内提示中写明**（违反合规模型第 3 条的文档级要求）：

| App | 位置 | 特化行为 | 应用内提示 | README | 判定 |
|---|---|---|---|---|---|
| calc | `apps_calc.cpp:320-324` | BOOT 单击=计算；PWR 单击=基本/科学页切换 | 无（仅源码头注释 :14） | 无 | 文档缺口，需补 |
| stopwatch | `apps_misc.cpp:104` | BOOT 单击=开始/暂停 | 无 | 无 | 文档缺口，需补 |
| sync | `apps_net.cpp:364` | BOOT 单击=立即同步 | 无 | 无 | 文档缺口，需补 |
| weather | `apps_weather.cpp:354` | BOOT 单击=刷新 | 无 | 无 | 文档缺口，需补 |
| music 播放页 | `apps_music.cpp:1126-1129` | BOOT 单击=音量−5；PWR 单击=音量+5 | 无 | 无 | 文档缺口，需补 |
| remote 终端 | `apps_remote.cpp:968-970` | BOOT/PWR=上下滚动；BOOT 长按=Ctrl-C | 无 | 部分（README:48 只写了 2×PWR 输入/Ctrl-C/断开，未写滚动） | 文档缺口，需补 |
| touchcal | `apps_cal.cpp:50` | 校准完成后 BOOT=退出 | 无 | 无 | 文档缺口，需补 |
| auth 令牌页 | `apps_auth.cpp:191` | BOOT/PWR=切换令牌 | 有但**文案与代码相反**（M5） | 无 | 修文案 |
| reader | `apps_files.cpp:493-495` | BOOT/PWR=翻页 | 有但**文案与全局约定相反**（M6） | 无 | 修文案 |

均为"功能特化"而非方向违规（代码方向本身与 BOOT=上/PWR=下 一致，除上述两处文案）。

---

## §4 系统服务型共享 API（建议在 docs 中明示的"合法共享面"）

以下跨文件调用经核实均为"系统服务型"（后台服务 ↔ 唯一前台 App），**不是**绕过 Intent 的跨 App 状态通道，属合规共享面；建议在 `docs/` 增加一页明确列出，防止后续被当成通用的跨 App 通道滥用：

| API / 数据 | 定义 | 调用方 | 说明 |
|---|---|---|---|
| `musicSetVolume/musicGetVolume/musicPlay/musicPlayStream/musicGetInfo/musicGetDownloadInfo/musicDownload/musicTogglePause` | audio.h/audio.cpp | apps_music（唯一 App 调用方） | 音频后台服务 API；音量/播放状态由服务持有，music 是唯一 UI |
| `netSavedCount/At/Has/Upsert/Remove/Clear`、`netScan/netBeginConnect/netConnectResult/netSyncTime` | net.h/net.cpp | apps_net（wifi/sync）；net.cpp 内部连接成功后自动 `netSavedUpsert` 持久化 | WiFi 服务与凭据库；仅 wifi App 读写 UI 入口 |
| `totpLoadFromSD/totpCount/totpAt` | store.h/store.cpp | main.cpp:141（启动）、apps_auth.cpp:33、apps_net.cpp:543（格式化后重载） | 系统级令牌库，重载入口统一走 `totpLoadFromSD` |
| `authPinGet/authPinSet/authPinClear` | store.h/store.cpp | apps_auth、apps_net:517 | PIN 服务 |
| `spotifyTokenGet` | online.h/online.cpp | apps_music（源切换提示、Spotify 搜索）、spotifyCfgApp | 只读面；对应 setter 已失效（A1） |
| `aiConfigGet/asrConfigGet` | ai.h、voice_input.h | apps_ai、voice_input | 只读 SD 配置；对应 setter 已失效（A2） |
| `g_powerOffReq/g_deepSleepReq` | app.h:64-65 | settings/power 置位，main 消费 | 系统级开关量，约定内合法 |
| `vpnProxyPoll` + vpn 文件级 `g_*` | apps.h:33、apps_vpn.cpp | main 循环 ↔ vpn App（同文件） | VPN 代理为系统服务；单文件内共享，建议文档注明"勿在其他 App 引用" |
| SD 卡配置文件约定：`/.act.data/{github.txt, mail 配置(NVS), v2ray.txt, vpn_state.txt, spotify.txt, ai.txt, totp.txt, notes.txt, readme.txt, ssh_key.txt, adb_devices.txt, mail_hdr.txt, mail_body_*.txt, music/*}` | 各 App | 各 App 各自读写自己的文件 | 本质是"SD 卡即配置面"；每文件应只有一个写入方 App（例外：`ssh_key.txt` 目前是 settings 写、无人读，见 M4） |

**明确不合规方向**（当前不存在，但需防回归）：任何 App A 直接调用 App B 的 xxxSet/xxxSave 去改 B 的配置（如 music 页直接改 mail 配置），应一律改为 startActivity 传 Intent。

---

## §5 修复优先级建议

**必修（本轮，按序）：**
1. A1（apps_music.cpp:1376 / online.cpp:44）：Spotify Token 静默丢失 —— 用户数据丢失+假成功，最恶劣。
2. A2（apps_ai.cpp:163 / ai.cpp:41 / voice_input.cpp:43）：AI/ASR 配置静默丢失 —— 同型。
3. H1（apps_net.cpp:300）：WiFi 已保存凭据静默优先，至少补提示。
4. H2（apps_net.cpp:510-570 六处）+ H3（apps_files.cpp:217/220）+ M1（apps_launcher.cpp:79）：`startActivity` 返回值检查，机械性小改动，可一次 PR 清零。
5. M5（apps_auth.cpp:191）+ M6（apps_files.cpp:493-495）：两处按键文案与实际方向相反，一行改动，直接误导用户。
6. M3（apps_social.cpp:1288）：邮件端口静默改 993。
7. M2（apps_cal.cpp:51/57）：`mgr.pop()` → `mgr.finish(IntentResult())`，补齐契约。

**建议本轮一并处理：** M4（ssh_key.txt 死写入，删除或接通，二选一需产品确认）。

**低危可延后至下轮：** L1-L8（均为"空输入/非法输入静默忽略或展示缺口"，无数据丢失风险）；§3 的 README 按键表补录可随任意一轮文档更新完成。

**零修复项：** 类型 4（draw 纯绘制）、类型 5（BACK 语义）本轮全量通过，无需改动。
