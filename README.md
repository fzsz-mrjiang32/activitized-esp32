# Activitized ePaper

运行在 **Waveshare ESP32-S3-Touch-ePaper-1.54 (V2)**（200×200 黑白墨水屏、FT6336 触摸、BOOT/PWR 双按键、ES8311 音频、SD_MMC）上的轻量微系统。开机全刷建立基线，日常局刷约 0.3s；关机走完整全刷波形并等 BUSY 完成再断电。

## 功能概览

- **桌面与输入**：3×3 分页 Launcher（19 个应用），4×3 软键盘（左 3×3 内容键 + 右列 `大小写/0`、`OK`、`删`；数字/符号合并；中文拼音候选整页翻页；**右上角语音输入**）。中文字库 8363 字形，覆盖简体中文、俄文西里尔、日文假名与 JIS 一级汉字、拉丁扩展；英文字体 Light 风格，修复最小字号笔画缺失。
- **网络与图标**：全部请求强制 HTTPS 并带全局 **RAM + SD 持久化 TTL 缓存**（`/cache/`，重启/断电后仍命中）；状态栏、桌面、文件/媒体等图标均来自网络下载的 **Tabler Icons (MIT)** 图标包（运行时优先拉取 HTTPS `icons.bin` 并缓存到 SD，断网退回由同一批 SVG 生成的内置点阵与 SD 缓存），**禁止手绘**。界面按 Google Material Design 3 规范统一：8px 网格、1px inset 分隔线、激活指示条、贴边滚动条，提示文案收敛到「关于」。
- **GitHub 与邮件**：GitHub 支持向下连续翻页（触底自动加载下一页，最多 9 页/180 条）、点按查看详情、PAT Token 登录（Bearer 提升限流）；配置 `/github.txt`、分页状态 `/github_state.txt`、事件缓存 `/github_cache.txt` 全部存 SD，离线可回看。IMAP 邮件配置与邮件头/正文缓存亦落 SD（`/mail.txt`、`/mail_hdr.txt`、`/mail_body_*.txt`），重复进入不重复登录收信。
- **WiFi**：支持保存多个网络密码到 SD 卡 `/wifi.txt`（替代单条 NVS），断线时按序自动轮连；WiFi 页「已保存网络」子页可查看、直连或删除，配置迁移兼容旧版 NVS。
- **音乐**：多音源（网易云 / Deezer / Spotify Web API）、搜索分页（每页 10 条）、专辑/歌手曲目浏览、歌词查看（LRCLIB 优先 + 网易云 lrc 兜底，支持中/俄/日/英）、在线歌曲收藏、搜索/收听历史落 SD、下载到 SD（含音频头校验与版权不可下载提示）、简洁列表与长文本滚动。
- **AI 与语音**：OpenAI 兼容 Chat Completions API（默认 DeepSeek，可在设置里改 URL/Key/模型）；软键盘语音输入经 ES8311 板载麦克风录制 16kHz WAV，上传 Whisper 兼容 `/audio/transcriptions` 转写上屏。
- **远程**：SSH / ADB / NC 三合一。SSH-2 自研客户端支持密码与 **SD 卡私钥**（未加密 Ed25519 / RSA PEM，通过文件管理 Activity 选择，PSA Crypto 签名）；ADB 走 WiFi 5555 `shell:`；NC 为原始 TCP 会话；共用终端视图与软键盘输入。
- **系统与本地**：电量 OCV 曲线 + EMA 滤波与插电开机检测；深度睡眠（PWR 短按 EXT1 唤醒）；定时关机（电源页 30 分 / 1 小时 / 2 小时）；无操作 60s 屏保（SD `/screensaver.bin` 优先，否则内置“原神”logo）；TOTP 验证器、天气、GitHub 动态、IMAP 邮件、笔记、阅读、计算器、秒表、文件管理。

## 按键说明

| 按键 | 常规列表 / 翻页 | 控件页面（设置等） | 软键盘输入 |
|---|---|---|---|
| **BOOT 单击** | 上一页 / 上移 | 上一控件 | 切换字符集 |
| **BOOT 双击** | 返回 | 返回 | 关闭键盘 |
| **BOOT 长按** | — | — | 提交 / 发送 |
| **PWR 单击** | 下一页 / 下移 | 下一控件 | 呼出编辑菜单 |
| **PWR 双击** | 确定 / 打开 | 确定 | 中文候选整页翻页 |
| **PWR 长按 1.5s** | 关机 | 关机 | 关机 |

> 电池冷启动时需按住 **PWR** 至芯片启动（GPIO17 完成供电自锁）后再松手。更完整的操作说明见设备「关于」页。

## 远程（SSH / ADB / NC）

入口：Launcher 第 3 页的「远程」。顶部切换模式，端口自动带入默认值（SSH 22 / ADB 5555 / NC 23）。

- **SSH 私钥登录**：设置 →「SSH 密钥」或远程 SSH 配置页「密钥」行，进入文件管理筛选 SD 卡上的私钥文件（`id_ed25519`、`id_rsa`、`*.pem`、`*.key`），点选即返回；「不使用密钥（密码登录）」清除选择。仅支持**未加密**的 OpenSSH Ed25519 与 RSA PKCS#1/PKCS#8 PEM，密钥内容不出设备，签名用 ESP32 PSA Crypto。
- **终端页**：点屏或 `2×PWR` 输入命令提交；`BOOT/PWR` 或滑动回滚历史；SSH 下 `BOOT` 长按发 `Ctrl-C`；`BOOT` 双击断开。
- **协议实现**（`ssh_crypto.cpp` / `ssh_client.cpp` / `ssh_term.cpp`）：`curve25519-sha256`、`aes128-ctr`、`hmac-sha2-256`、`pty-req`(28×12) + `shell`，含 20s keepalive；**不校验服务器主机密钥签名**，仅打印 SHA-256 指纹到串口，安全性类似桌面客户端的 `StrictHostKeyChecking no`；不支持 vim/top 等全屏光标寻址程序。密码明文存 NVS，仅用于可信设备。

## SD 卡文件（FAT32）

应用层路径均以 `/` 开头：

| 路径 | 用途 |
|---|---|
| `/totp.txt` | TOTP 密钥列表（`Issuer:Base32Secret` 或 `otpauth://totp/...`） |
| `/wifi.txt` | 多个 WiFi 凭据（`ssid\tpass` 逐行，最近连接优先） |
| `/cache/` | 全局 HTTPS 响应缓存（`<hash>.cache`，首行 UTC 过期时间） |
| `/github.txt` / `/github_state.txt` / `/github_cache.txt` | GitHub 用户名与 Token / 已加载页数 / 事件离线缓存 |
| `/mail.txt` / `/mail_hdr.txt` / `/mail_body_*.txt` | IMAP 账号配置 / 邮件头缓存 / 正文缓存 |
| `/readme.txt` / `/notes.txt` | 阅读器默认文本 / 笔记 |
| `/screensaver.bin` | 自定义屏保（200×200 1-bit，恰好 5000 字节） |
| `/icons.bin` | 网络图标包缓存（42×2000 = 8400 字节） |
| `*.mp3` / `*.m3u` | 本地音乐与歌单 |
| `/music/fav.m3u` | 本地「我喜欢」 |
| `/music/fav_online.tsv` | 在线歌曲收藏 |
| `/music/search_hist.txt` / `/music/play_hist.txt` | 搜索历史 / 收听历史 |
| `/music/.tmp_dl.mp3` | 下载临时文件（完成后重命名） |
| `id_ed25519` / `id_rsa` / `*.pem` | SSH 私钥（远程中配置选择） |

## 构建与工具

```bash
cd ~/项目/activitized-esp32/activitized-esp32
~/.platformio/penv/bin/pio run -e esp32s3 -j 8
```

`tools/` 辅助脚本：
- `png_to_array.py`：PNG → 200×200 1-bit 数组或 `screensaver.bin`
- `gen_bmfont.py`：生成英文字体点阵 `src/bmfont_data.cpp`
- `gen_cnfont_ext.py`：扩展中文字库（俄文/假名/JIS 汉字/拉丁扩展）`src/cnfont_data.cpp`
- `remap_pinyin.py`：字库扩展后重映射 `kPyChars` 索引
- `gen_icons.py`：从 Tabler Icons 网络 SVG 生成 `src/icons_data.cpp` 与 `tools/iconpack/icons.bin`
