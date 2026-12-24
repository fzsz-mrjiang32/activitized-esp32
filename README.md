# ePaper Touch Example — Activity 栈 + 差分刷屏 + TOTP

适配 **Waveshare ESP32-S3-Touch-ePaper-1.54 (V2)**（200×200，FT6336 触摸，PCF85063 RTC）。
只演示三件事：Activity 栈怎么组织、墨水屏怎么只刷变化的部分、TOTP 怎么挂上去。
触摸只做**单击（按下沿）**，不做手势；整屏都是热区，小屏不用精细命中。

## 文件

| 文件 | 作用 |
|---|---|
| `src/config.h` | 全部引脚、触摸方向宏、刷屏阈值 |
| `src/canvas.{h,cpp}` | 1-bit 画布（5KB），继承 Adafruit_GFX，含 `diff()` |
| `src/display.{h,cpp}` | GxEPD2 封装：全刷/局刷判定、残影计数 |
| `src/touch.{h,cpp}` | FT6336 读点，按下沿触发，坐标映射到 0..199 |
| `src/rtc.{h,cpp}` | PCF85063 读/写时间（BCD） |
| `src/totp.{h,cpp}` | Base32 + HMAC-SHA1 动态截断（mbedtls） |
| `src/app.h` `src/manager.cpp` | `App` 函数表 + `AppManager` 栈（push/pop/tick/dispatch） |
| `src/apps.{h,cpp}` | Launcher（两行大按钮）、TOTP（多账号、点一下切换）、Clock |
| `src/main.cpp` | setup/loop：触摸、BOOT 键返回、tick、重绘 |

## 跑起来

1. 用 PlatformIO 打开（`platformio.ini` 已配好 GxEPD2 和 Adafruit GFX）。
2. 烧进去。首次上电会先全刷一次（约 2s），显示 `APPS` 两行。
3. 点 "TOTP" 这一行进入，点任意位置切换账号；按 **BOOT 键返回**。
4. TOTP 里的 `DEMO-A / DEMO-B` 是示例密钥，改成自己的 base32 串即可。

## 三个关键点

**1. 刷新策略（`display.cpp`）**

```
dirty = canvas.diff(prev)                 // 整屏没变 -> 不刷
if 面积 > 35% 或 连续局刷 >= 12 次 -> 全刷 2s
else                              -> 局刷 0.3~0.4s
```

推像素走的是 `_epd.drawPixel()` + `_epd.display(!full)`，全用 GxEPD2 的公开 API，
不需要动它的内部缓冲。`_partialCount` 到上限强制全刷，专门治墨水屏残影。
TOTP 的倒计时条按 5 秒分段，就是为了少触发局刷。

**2. Activity 栈（`manager.cpp`）**

`push()` 调旧栈顶 `pause`、新 App `create/resume`；`pop()` 调 `pause/destroy` 并恢复下层。
`tickMs` 不为 0 的 App 会定时收到 `TICK`（TOTP/Clock = 1000ms，Launcher = 0）。
`Event::BACK` 由 BOOT 键产生，统一走 `pop()`。

**3. 该改的地方**

- 屏型号：`display.h` 里 `typedef GxEPD2_154_D67 Panel;`，如果 wiki 的例程用的是别的驱动，换这一行；
- 触摸方向：`config.h` 的 `TOUCH_SWAP_XY / INVERT_X / INVERT_Y`，三个宏试一下就知道；
- 触摸坐标我按 0..199 原样映射，若读数超过 199 说明板子用的是别的分辨率配置，去掉 clamp 看原始值再定标。

## 没做的（留给你）

- **深睡**：`display.hibernate()` 已经写好（`epd.hibernate()` + 拉低 `EPD3V3 EN`），
  外挂 `esp_deep_sleep_start()` + BOOT 键 ext1 唤醒即可；注意睡之前把 FT6336 写进 monitor 模式，
  否则触摸 IC 的几百 µA 会把深睡电流全吃掉。
- **密钥存储**：现在密钥是源码里的常量，正式用要挪到 NVS + PIN 派生密钥加密。
- **NTP**：现在只靠 RTC / 编译时间，连 WiFi 后 `configTime()` 校一次时并写回 RTC 更稳。
- 电池电量（GPIO4 ADC）、SHTC3 温湿度、ES8311 音频都没碰。
