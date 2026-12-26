# Activitized ePaper — ESP32-S3 200×200 电子墨水屏小系统

适配 **Waveshare ESP32-S3-Touch-ePaper-1.54 (V2)**（200×200 墨水屏，FT6336 触摸，
PCF85063 RTC，ES8311 音频，SDMMC 1-bit SD 卡）。

## 功能

- **2×2 分页 Launcher**：64px 图标，4 页；左右滑动 / BOOT 单击下一页、PWR 短按上一页。
- **状态栏**：时间、WiFi 信号、电池电量（ADC 4 号脚 1:2 分压）。
- **软键盘**：不直接点小键；滑动或点击画面四向移动高亮，点**画面中央**确认高亮键。
  BOOT 单击=确认，PWR 短按=退格，BOOT 双击=返回。
- **WiFi + NTP**：扫描/连接/保存凭据（NVS），连上后自动 `configTzTime` 对时并写回 RTC。
- **Authenticator**：TOTP 令牌从 SD 卡 `/totp.txt` 读取；4 位 PIN 保护（NVS 保存，
  设置里可清除重设）；支持多位/周期/otpauth 链接。
- **计算器**：表达式输入 + 递归下降求值；加减乘除、括号、幂、百分比、
  sin/cos/tan/asin/acos/atan/ln/log/sqrt/abs、π/e、ANS、DEG/RAD、两页键盘。
- **文件浏览器 + 阅读器 + 笔记（软键盘编辑保存到 SD）**。
- **MP3 播放器**：minimp3 解码 + ES8311/I2S；递归扫描 `/sdcard` 下 `.mp3`。
- **秒表、电池信息、触摸校准、设置、关于、关机**。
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

设置 → **Touch Cal**，依次点屏幕上的 3 个十字，自动解出 raw→屏幕 的 2×3 仿射矩阵并保存到 NVS，
可修正偏移、缩放、XY 交换、镜像。BOOT 单击进入高亮项，PWR 短按切换项。

## SD 卡文件

| 路径 | 说明 |
|---|---|
| `/totp.txt` | 每行 `Issuer:Base32Secret` 或 `otpauth://totp/...`，`#` 为注释 |
| `/readme.txt` | Reader 默认文本（最长 12KB） |
| `/notes.txt` | Notes 编辑内容（最长 4KB） |
| `*.mp3` | Music / Files 播放，任意子目录（最多 32 首） |

## 源码结构

| 文件 | 作用 |
|---|---|
| `src/config.h` | 引脚、时区、按键时长等 |
| `src/canvas.{h,cpp}` | 1-bit 画布，继承 Adafruit_GFX |
| `src/display.{h,cpp}` | 官方 SSD1681 驱动移植（全刷 base image + 0.3s 局刷） |
| `src/touch.{h,cpp}` | FT6336 触摸 + 三点校准（NVS 仿射矩阵） |
| `src/keyboard.{h,cpp}` | 高亮导航软键盘 |
| `src/ui.{h,cpp}` | 文本/居中/按钮/图标/状态栏/滚动视图 |
| `src/net.{h,cpp}` | WiFi 扫描连接、NTP 对时写 RTC |
| `src/store.{h,cpp}` | SD 卡读写、TOTP 令牌解析、PIN 存储 |
| `src/audio.{h,cpp}` | ES8311 + I2S + minimp3 播放任务 |
| `src/totp.{h,cpp}` | Base32 + HMAC-SHA1（PSA Crypto） |
| `src/power.{h,cpp}` | 电池电压/电量 |
| `src/rtc.{h,cpp}` | PCF85063 |
| `src/apps_*.cpp` | 各应用 + 启动器 |
| `src/main.cpp` | setup/loop：触摸、按键状态机、刷新 |

## 构建 / 烧录

```bash
~/.platformio/penv/bin/pio run -e esp32s3 -j 8
~/.platformio/penv/bin/pio run -e esp32s3 -t upload --upload-port /dev/ttyACM0
```
