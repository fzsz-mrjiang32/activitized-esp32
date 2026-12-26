# Activitized ePaper — ESP32-S3 200×200 电子墨水屏小系统

适配 **Waveshare ESP32-S3-Touch-ePaper-1.54 (V2)**（200×200 墨水屏，FT6336 触摸，
PCF85063 RTC，ES8311 音频，SDMMC 1-bit SD 卡）。

## 功能

- **3×3 分页 Launcher**：白底 40px Tabler 线性图标（无黑底，残影更少），2 页共 15 个应用；左右滑动 / BOOT 单击下一页、PWR 短按上一页。
- **紧凑状态栏（14px）**：左时间、居中当前 App 中文名、右 WiFi 4 格信号 + 电池（充电显示闪电）。
- **中文界面 + 统一字体**：内置 6826 个汉字的 16×16 / 12×12 点阵，英文/数字用 Noto Sans 13/17px 点阵、时间用 JetBrains Mono 40px 点阵，全部界面中文化。
- **软键盘**：支持英文 QWERTY / 大写 / 数字 / 符号 / **中文拼音输入**（400 音节，候选条按常用度排序）。
  不直接点小键；滑动或点击四向移动高亮，点**画面中央**确认。BOOT 单击=确认，PWR 短按=退格，BOOT 双击=返回。
- **WiFi + NTP**：扫描/连接/保存凭据（NVS），支持中文 SSID 与信号格显示；连上后自动对时并写回 RTC。
- **天气**：Open-Meteo（免 Key，HTTPS）实时天气 + 三天预报，点城市名可用拼音输入法修改城市。
- **在线音乐**：网易云公开搜索接口 + 外链流播（HTTP 流式解码 MP3），同时支持本地 SD 卡 MP3。
- **Authenticator**：TOTP 令牌从 SD 卡 `/totp.txt` 读取；4 位 PIN 保护（NVS 保存，设置里可清除重设）；支持多位/周期/otpauth 链接。
- **计算器**：表达式输入 + 递归下降求值；加减乘除、括号、幂、百分比、
  sin/cos/tan/asin/acos/atan/ln/log/sqrt/abs、π/e、ANS、DEG/RAD、两页键盘。
- **文件浏览器 + 阅读器 + 笔记（软键盘编辑保存到 SD）**。
- **本地 / 在线音乐播放器**：minimp3 解码 + ES8311/I2S；递归扫描 SD 卡 `.mp3`，在线可搜索播放。
- **秒表、电池信息、触摸校准、设置（含 SD 状态/格式化）、关于、关机**。
- **刷新**：逐条移植官方 SSD1681 驱动（LUT/局刷波形），开机全刷一次，之后全部整帧局刷（约 0.3s）。

## 物理按键

| 操作 | 作用 |
|---|---|
| BOOT 单击 | `Event::KEY`，留给当前 App（确认 / 翻页 / 启动秒表 / 计算等） |
| BOOT 双击 | `Event::BACK` 返回上一级（软键盘打开时先关键盘） |
| PWR 短按 | `Event::KEY2`，留给当前 App（退格 / 上一页 / 切换计算器页等） |
| PWR 长按 1.5s | 关机（屏休眠 + 释放电池锁存） |

冷启动电池供电时需要按住 PWR 到芯片启动（看到 LED / 串口输出）再松手，
固件启动第一时间把 GPIO17 拉高自锁，之后无需再按。

## 触摸校准

设置 → **触摸校准**，依次点屏幕上的 3 个十字，自动解出 raw→屏幕 的 2×3 仿射矩阵并保存到 NVS，
可修正偏移、缩放、XY 交换、镜像。BOOT 单击进入高亮项，PWR 短按切换项。

## SD 卡文件

SD 卡必须为 **FAT32**（固件不支持 exFAT/NTFS）；挂载失败时可在 设置 → 格式化 SD 卡 中格式化为 FAT32。
应用层路径均以根目录 `/` 开头（内部挂载点 `/sdcard` 由 SD_MMC 自动添加，不要写进文件路径）。

| 路径 | 说明 |
|---|---|
| `/totp.txt` | 每行 `Issuer:Base32Secret` 或 `otpauth://totp/...`，`#` 为注释 |
| `/readme.txt` | Reader 默认文本（最长 12KB） |
| `/notes.txt` | Notes 编辑内容（最长 4KB） |
| `*.mp3` | 本地 Music / Files 播放，任意子目录（最多 32 首） |

## 电量估算

锂电 OCV 分段曲线 + 9 次采样中值 + 快/慢双 EMA + 毛刺钳位 + 百分比限速；
通过快慢 EMA 压差检测充电/拔线，充电时查表前做端电压补偿，避免 90% 附近跳变与误判。

## 源码结构

| 文件 | 作用 |
|---|---|
| `src/config.h` | 引脚、时区、按键时长等 |
| `src/canvas.{h,cpp}` | 1-bit 画布，继承 Adafruit_GFX |
| `src/display.{h,cpp}` | 官方 SSD1681 驱动移植（全刷 base image + 0.3s 局刷） |
| `src/touch.{h,cpp}` | FT6336 触摸 + 三点校准（NVS 仿射矩阵） |
| `src/text.{h,cpp}` | UTF-8 混排文字绘制（点阵字体 + 汉字点阵，测量不落笔） |
| `src/bmfont.h` / `bmfont_data.cpp` | Noto Sans / JetBrains Mono 1-bit 点阵字体（自动生成） |
| `src/icons.h` / `icons_data.cpp` | Tabler Icons 40×40 点阵图标（MIT，自动生成） |
| `src/cnfont.{h,cpp}` / `cnfont_data.cpp` | 点阵字库与拼音候选表（自动生成） |
| `src/pinyin_data.cpp` | 拼音音节 → 候选字（自动生成） |
| `src/keyboard.{h,cpp}` | 高亮导航软键盘（含中文拼音） |
| `src/online.{h,cpp}` | 网易云搜索 / 外链解析 / URL 编码 |
| `src/ui.{h,cpp}` | 状态栏/点阵图标/卡片/进度条/滚动视图 |
| `src/net.{h,cpp}` | WiFi 扫描连接、NTP 对时写 RTC |
| `src/store.{h,cpp}` | SD 卡读写（FAT32 重试/格式化）、TOTP 令牌解析、PIN 存储 |
| `src/audio.{h,cpp}` | ES8311 + I2S + minimp3 播放任务（本地 + HTTP 流） |
| `src/totp.{h,cpp}` | Base32 + HMAC-SHA1（PSA Crypto） |
| `src/power.{h,cpp}` | 电池电压 OCV 曲线/滤波/充电检测 |
| `src/rtc.{h,cpp}` | PCF85063 |
| `src/apps_*.cpp` | 各应用 + 启动器 |
| `src/main.cpp` | setup/loop：触摸、按键状态机、刷新 |

## 构建 / 烧录

```bash
~/.platformio/penv/bin/pio run -e esp32s3 -j 8
~/.platformio/penv/bin/pio run -e esp32s3 -t upload --upload-port /dev/ttyACM0
```
