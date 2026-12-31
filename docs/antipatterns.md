# 外置应用、远端认证与 ELF 加载反模式库（AP-01 至 AP-14）

本文记录本仓库真实修过的坑和外置应用商店必须守住的边界。每条按编号与名称、典型代码片段、后果与根因、正确写法、对应拦截测试五段列出。规则由 `tests/compliance.py` 用确定性词法视图扫描，双向验证在 `tests/test_antipatterns.py`。

## AP-01 选钥取消清空原路径（`auth_cancel_clears_key`）

典型代码片段：

```cpp
s->keyPath = r.ok ? r.data : "";
```

后果与根因：历史真实出处 `src/apps_remote.cpp` 修复前约行号 790（`rmOnResult` 的 `IR_PICK_KEY` 分支，标注为修复前约行号）。用户在文件选择器按返回取消时 `r.ok=false`、`r.data=""`，这行把原 `keyPath` 一并清空。根因是把「本次选择结果为空」和「用户主动删除已保存私钥」混成同一个赋值。下次连接落到没有私钥的状态，再配合隐式推导就会意外改变认证方式。

正确写法：

```cpp
// 只在 r.ok && !r.data.isEmpty() 且新私钥通过 sshKeyPickApply 校验后替换 s->keyPath
sshKeyPickApply(shadow, r.ok, pickedPath, holderLoaded);
// 取消（SSH_PICK_UNCHANGED_CANCEL）与坏钥（SSH_PICK_KEEP_OLD_BAD_KEY）都不改 st
```

对应拦截测试：`compliance.py` 的 `auth_cancel_clears_key` 规则扫描 + `core_unit_main` 行为 mutant `pick_cancel_clear`。

## AP-02 SSH 私钥不可用静默回退密码（`ssh_silent_pass_fallback`）

典型代码片段：

```cpp
if (keyPath.length() && keyLoaded) connectKey(); else connectPass();
```

后果与根因：历史真实出处 `src/apps_remote.cpp` `PH_CONNECTING` 修复前约行号 582-588 与 `rmOnResult` 私钥加载失败时清空 key 的旧分支（修复前约行号）。用户明确选了私钥登录，私钥格式坏或服务端拒绝公钥时却拿 NVS 里的密码继续试：一方面把认证失败伪装成成功，另一方面在服务器端多刷一次密码失败记录。根因是用 `keyPath`/`keyLoaded` 临时状态推导认证方式，而不是把 `authMethod` 作为唯一事实来源。

正确写法：

```cpp
AuthInput ai{authMethod, hasPassword, hasKeyPath, keyLoaded};
AuthDecision d = sshAuthDecide(ai);  // KEY 模式坏钥只返回 REJECT，USE_KEY 失败绝不调 ssh.connect
if (d.action == USE_KEY) connectWithKey(...);
else if (d.action == USE_PASSWORD) connect(...);
else showAuthError(authErrText(d.errCode));
```

对应拦截测试：`ssh_silent_pass_fallback` 规则、`core_unit_main` 的 `auth_fallback` mutant 与 2×2×2×2 穷举矩阵。

## AP-03 ADB 配对码不足 6 位静默清空并直连（`adb_code_silent_truncate`）

典型代码片段：

```cpp
if (s->adbPairCode.length() < 6) s->adbPairCode = "";
```

后果与根因：历史真实出处 `src/apps_remote.cpp` 键盘回调修复前约行号 563 与 `adbPairSubmit` 非 6 位直落 5555 直连的旧逻辑（修复前约行号）。用户误输 5 位码，输入框里的内容被悄悄抹掉，随后设备直接向 `host:5555` 发起未认证连接，用户还以为是配对流程出错。根因是把非法中间输入当成「未填写配对码」。

正确写法：

```cpp
uint8_t act = adbPairDecide(s->adbPairCode.c_str());  // 只 trim 首尾空白，不修改原输入
if (act == ADB_PAIR_INVALID) { s->phase = PH_ERR; return; }  // 报错且不发起配对/直连
// act == ADB_PAIR_DIRECT 才直连 5555；act == ADB_PAIR_RUN 用 adbPairExtractCode 取 6 位码配对
```

对应拦截测试：`adb_code_silent_truncate` 规则 + `pair_invalid_direct` mutant 与 ADB 动作计数测试。

## AP-04 跨 Activity 全局变量传路径（`cross_app_global`）

典型代码片段：

```cpp
extern String g_selectedPkgPath;  // appmgr 写、files/elfrun 读
```

后果与根因：ESP32-S3 单地址空间且无 MMU，全局 `String` 的生命周期与 Activity 栈不同步。子页返回后全局字符串可能还留着上次路径，下次进入别的入口被误用；赋值时还会触发堆碎片。根因是绕过框架已有的 Intent / IntentResult 契约自己开侧信道。

正确写法：

```cpp
mgr.startActivity(Intent(IA_PICK_FILE, "files", String(), ".elf"), IR_PICK_ELF);
// 子页 finish(IntentResult(...)) 后在本 Activity 的 onResult(r) 里按 r.requestCode 处理
```

对应拦截测试：`cross_app_global` 规则 + `tests/test_intent.py::test_no_global_coupling` 禁用名元组。

## AP-05 绕过 Activity API 直接运行或弹栈（`bypass_activity_api`）

典型代码片段：

```cpp
void openRunNow(const char* p) {
  elfModuleRunFile(p, nullptr, 0, summary);  // appmgr 里跳过确认页
  mgr.pop();                                 // 自行弹栈破坏 requestCode 回填
}
```

后果与根因：`elfModuleRunFile` 会直接分配内部可执行 RAM 并跳到模块入口。在列表/管理器里直调会跳过 `elfrun` 详情页的二次确认；自行 `mgr.pop()` 则不会把子页压栈时保存的 `requestCode` 回填给父页 `onResult`，调用方收到 `rc=0` 无法区分是选钥还是运行回传。仓库只有 `elf_runner.cpp` 白名单内可调用 `elfModuleRunFile`。

正确写法：

```cpp
bool okStart = mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgPath, String(entry.id)), IR_RUN_ELF);
if (!okStart) s->notice = "无法打开运行页";
// 返回用 mgr.finish(IntentResult(ok, data))，由 AppManager 恢复 requestCode 后回调 onResult
```

对应拦截测试：`bypass_activity_api` 规则 + `tests/test_appmgr_intent.py` 的源码契约与 FakeManager 路由模型。

## AP-06 同时遍历 DT_RELA 与 SHT_RELA 重复重定位（`double_reloc`）

典型代码片段：

```cpp
// 同一批 R_XTENSA_RELATIVE 先按 DT_RELA 加一次 bias，又按 SHT_RELA 加一次
applyRela(dynRela); applyRelaSec(SHT_RELA);
```

后果与根因：加载器的重定位语义是 `*P = load_bias + *P`（加数在目标初值里，链接脚本 `RELA` 项 `r_addend=0`）。对同一槽位执行两次后就变成 `load_bias*2 + *P`，函数指针和数据指针指到映射块外的地址。Xtensa windowed ABI 下跳错地址往往在 `callx8` 窗口切换时才崩，栈帧已损坏，很难回溯。

正确写法：加载器只走 `PT_DYNAMIC` 里的 `DT_RELA/DT_RELASZ/DT_RELAENT`（实现见 `src/elf_loader.cpp`），`SHT_RELA` 常量不进入生产头文件，节表仅用于非加载元数据读取与诊断。重定位类型只放行白名单（`R_XTENSA_RELATIVE` 等），其余直接拒绝。

对应拦截测试：`double_reloc` 规则 + `tests/test_elf_loader.py` 回归测试（含 RELATIVE 加数与错误重定位负例）。

## AP-07 扫描或 onIntent 中自动执行 ELF（`scan_auto_exec`）

典型代码片段：

```cpp
int appPkgsScan(AppPkgEntry* out, int max) {
  // ... opendir 读目录 ...
  elfCallEntry(img, hooks, api, nullptr, 0, &rc, nullptr);  // 开屏即跑不可信代码
}
```

后果与根因：扫描发生在启动、切页或收到 Intent 的路径上，没有任何用户二次确认。外置 ELF 是无沙箱机器码，ESP32-S3 无 MMU，扫描即运行意味着只要 SD 卡或商店目录里被放进一个文件就会获得固件全部权限（包括 NVS 密码与 WiFi 凭证）。

正确写法：`appPkgsScan` 和 `modulesScan` 只做文件名过滤、ELF 头/重定位只读预检（`elfInspect` / `elfModuleInspectFile`）与元数据解析。执行入口必须经 `elfrun` 详情页用户二次确认后才调用。

对应拦截测试：`scan_auto_exec` 规则（限定扫描/刷新/`onIntent` 函数体匹配 `elfCallEntry/elfModuleRunFile/elfRun`）+ QEMU 集成测试验证映射后立即 `elfUnload`。

## AP-08 在 PSRAM 中分配并执行代码（`exec_in_psram`）

典型代码片段：

```cpp
void* alloc_exec_fallback(uint32_t size) {
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);  // Octal PSRAM 数据缓冲标志
}
```

后果与根因：ESP32-S3 的 PSRAM 通过缓存映射给数据访问，不具备内部 SRAM 那种取指执行属性；内部 RAM 不够时回退到 SPIRAM，随后跳转执行会立即触发指令取指异常或总线错误。根因是把普通数据缓冲分配标志 `MALLOC_CAP_SPIRAM` 当成可执行内存兜底。

正确写法：可执行块只用内部 RAM 且带执行能力标志（`heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC)` 或固件既有的内部可执行分配封装），分配不到就返回 `ELF_ERR_ALLOC` 拒绝运行，绝不降级到 PSRAM。普通音频/屏保数据缓冲用 PSRAM 不受此规则限制。

对应拦截测试：`exec_in_psram` 规则（限定 `*alloc_exec*` 函数体或单次 `heap_caps_malloc` 同时出现 SPIRAM 与 EXEC）+ `test_elf_loader.py` 的可执行内存分配检查。

## AP-09 未核对 HTTP 状态与哈希就覆盖正式包（`unverified_download_commit`）

典型代码片段：

```cpp
File f = SD_MMC.open("/.act.data/modules/hello_demo.elf", FILE_WRITE);
f.print(httpBody);  // 403 限流 HTML 或半包直接覆盖唯一旧包
```

后果与根因：FATFS 没有事务日志，`SD_MMC.open(..., FILE_WRITE)` 会立即截断旧文件。若代理返回 403 限流页、200 半包或比特翻转内容，唯一可运行的旧包当场损坏，设备重启后也恢复不回来。根因是把网络流直接写进最终文件，缺少临时文件、大小与 SHA-256 校验及原子改名边界。

正确写法：只写 `<id>.elf.part`，关闭落盘后核对 `size` 与 `sha256`、跑 `elfPrecheck` 与内嵌 meta 一致性，再执行同目录 `.elf -> .elf.bak` 备份后 `rename(.part, .elf)`，提交失败用 `.bak` 回滚。HTTP 状态只接受 200，重定向只跟 HTTPS。

对应拦截测试：`unverified_download_commit` 规则 + `commit_no_sha` mutant + POSIX 沙盒 22 类故障矩阵的旧包哈希不变断言。

## AP-10 失败分支裸 return 泄漏 .part（`part_file_leak`）

典型代码片段：

```cpp
bool fetchPartFile(PkgFs& fs, const char* partPath, bool netOk) {
  PkgFd fd = fs.openWriteTrunc(partPath);
  if (!fd) return false;      // 前面或后面的失败分支留下 .part
  if (!netOk) return false;   // 没有 close/remove(part)，下次扫描还可能误收
  fs.close(fd);
  return true;
}
```

后果与根因：`.elf.part` 不断残留会占满 SD 卡簇，且中断状态对用户不可见。若临时文件直接以 `.elf` 结尾命名，独立 `.elf` 扫描器会把它当成正式包列出并尝试预检。根因是函数每个错误出口各自 return，清理责任分散。

正确写法：统一收口到 `finishFail` / 失败清理函数，在 return 前关闭句柄、删除 `.part`、必要时恢复 `.bak`；临时文件名固定 `<id>.elf.part` 且扫描器显式排除 `.part/.bak`。

对应拦截测试：`part_file_leak` 规则（函数体内写 `.part` 且存在裸 `return false;` 且无 `remove/unlink` 清理）+ 全部事务测试的 0 `.part`/0 `.bak` 断言。

## AP-11 越界或小于触控下限的 UI 框（`ui_invalid_box`）

典型代码片段：

```cpp
uiOutlined(c, 5, 190, 40, 20);      // y+h=210 超出 200 高墨水屏
CBox(5, 150, 20 + 19, 20);          // 表达式求值后宽 39 < 40
```

后果与根因：墨水屏逻辑分辨率只有 200×200，画布越界绘制会写出屏幕缓冲区边界；宽小于 40 或高小于 20 的按钮在电阻/电容触摸上很难一次点中。只用数字正则匹配字面量会漏掉 `99+2`、`20+19` 这类常量表达式绕过。

正确写法：所有固定按钮坐标用 `constexpr int` 声明，配 `static_assert` 验证 `x>=0, y>=0, w>=40, h>=20, x+w<=200, y+h<=200` 及相邻框不重叠，并用 `COMPONENT_ASSERT_TOUCHABLE(w, h)` 在编译期拒绝小控件。仅用于禁用的隐藏哨兵 `CBox(-100, -100, 1, 1)` 由规则显式豁免。

对应拦截测试：`ui_invalid_box`（AST 白名单求值整数 `+ - * //`）+ 6 组 `touch_box` 编译正反断言。

## AP-12 对非 NUL 结尾的 .act.meta 切片用 strlen/strstr（`nul_overread`）

典型代码片段：

```cpp
size_t metaLenBad(const char* metaRaw) {
  return strlen(metaRaw);  // .act.meta 契约不带结尾 NUL
}
```

后果与根因：`.act.meta` 是 ELF 节字节切片，规范明确不带 NUL 终止符。`strlen`/`strstr` 会一直往后扫，越过 `sh_size` 读到 `.act.icon` 或相邻节，甚至在节尾恰好位于文件末尾时读到映射缓冲区之外。无 MMU 的 ESP32-S3 没有页保护兜底，轻则解析到错位内容，重则 LoadStoreError。

正确写法：用带显式长度的 `ActByteReader` / `(data, len)` 切片接口 `actMetaParse` / `actMetaParseReader` 与 `actjson::init(p, data, len)`；所有字符扫描都以 `pos < n` 为上界，不调用无长度参数库函数。解析成功前输出结构体清零。

对应拦截测试：`nul_overread` 规则（含 `act_meta.cpp` 全文禁 `strlen/strstr`）+ ASan/UBSan 下全前缀截断与非零哨兵尾随切片测试。

## AP-13 对 ELF 字节偏移做强转指针对齐解引用（`unaligned_elf_deref`）

典型代码片段：

```cpp
uint32_t shoff = *(const uint32_t*)(buf + 32);
```

后果与根因：ELF32 字段本身按字节流紧密排列（如 `sh_name` 偏移 0 但节头起始 `e_shoff` 可能非 4 对齐，或字段偏移非对齐），Xtensa 对非自然对齐的 32 位 `l32i` 加载会触发 `LoadStoreError` 硬件异常；x86 默认能跑但 UBSan `-fsanitize=alignment` 会立刻报 misaligned load。根因是把外部字节数组当成 C 结构体内存直接解引用。

正确写法：用逐字节拼装的小端读取函数（如 `act_meta.cpp` 的 `rd32le` / `elf_loader` 内部的 `rd32`），或用 `memcpy` 拷入局部 `uint32_t` 后转换字节序，绝不直接 `*(const uint32_t*)(ptr)`。

对应拦截测试：`unaligned_elf_deref` 规则 + UBSan alignment 检查 + QEMU 真实 Xtensa 执行解析测试。

## AP-14 商店或跳转使用明文 http:// 字面量（`plaintext_http_url`）

典型代码片段：

```cpp
String url = "http://mirror.example/store/x.elf";  // 代理前缀也不能写 http://...
```

后果与根因：明文 HTTP 没有传输机密性也没有服务端身份保证，中间人可以替换成恶意 `.elf` 或伪造 `302` 把客户端带去任意地址。虽然商店有 SHA-256 校验，但索引本身若也走明文下载，攻击者可连索引一起换掉。固件现有 `startsWith("http://")` 判断只是拒绝前缀，不是允许写明文地址。

正确写法：包、索引、跳转目标与代理前缀一律 `https://`。重定向只接受绝对 `https://` 或以单个 `/` 开头的站内路径（拒绝 `http://` 与 `//` 协议相对地址），前缀规范化后用 `storeBuildUrl` 拼装。仅允许保留 `url.startsWith("http://")` 这类精确拒绝判断。

对应拦截测试：`plaintext_http_url` 规则（匹配 `"http://<非空内容>"`，不误伤 `"http://"` 拒绝判断）+ `storeBuildUrl`/`storeResolveRedirect` 纯函数拒绝明文测试。
