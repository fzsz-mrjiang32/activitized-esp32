#pragma once
// Waveshare ESP32-S3-Touch-ePaper-1.54 (V2) 引脚定义
// 来源：微雪官方 ESP32-S3-ePaper-1.54 仓库 user_config.h / board_cfg.h
// 换板子时只改这一个文件。

// ---- e-Paper (SPI) ----
#define PIN_EPD_EN    6    // EPD3V3 EN，低电平给屏和触摸供电，高电平断电
#define PIN_EPD_BUSY  8
#define PIN_EPD_RST   9
#define PIN_EPD_DC    10
#define PIN_EPD_CS    11
#define PIN_EPD_SCK   12
#define PIN_EPD_MOSI  13

// ---- 触摸 FT6336 + RTC PCF85063 + ES8311 共用 I2C ----
#define PIN_TP_SDA    47
#define PIN_TP_SCL    48
#define PIN_TP_INT    21
#define PIN_TP_RST    7
#define FT6336_ADDR   0x38
#define PCF85063_ADDR 0x51
#define ES8311_ADDR   0x18   // 官方 8bit 地址 0x30 >> 1

// ---- 电源锁存 / 按键 ----
// V2 板电池供电时，PWR 键按下只瞬时导通电源；MCU 必须在启动第一时间把
// GPIO17(BAT Control) 拉高自锁，松开 PWR 后板子才能继续供电。
#define PIN_VBAT_CTRL 17
#define PIN_PWR_KEY   18   // PWR 键，低电平有效；长按关机
#define PIN_KEY_BOOT  0    // BOOT 键，低电平有效，本程序里当“返回”
#define PIN_BATT_ADC  4    // ADC1_CH3，电池电压 1/2 分压（官方 01_ADC_Test）

// ---- 板载 LED（低电平点亮，见微雪官方 led_test_task）----
#define PIN_LED       3

// ---- SD 卡（SDMMC 1-bit，见官方 sdcard_bsp.cpp）----
#define PIN_SD_CLK    39
#define PIN_SD_CMD    41
#define PIN_SD_D0     40
// SD_MOUNT 只用于 SD_MMC.begin 的挂载点；SD_MMC.open()/FS 层会自动加挂载点前缀，
// 所以应用层路径统一用 SD_ROOT("/") 开头（例如 "/totp.txt"）。
#define SD_MOUNT      "/sdcard"
#define SD_ROOT       "/"
// 所有应用数据与缓存统一收敛到隐藏目录 /.act.data，根目录不再散落文件。
// 应用层（SD_MMC.open / sdReadText / sdWriteText）路径用 ACT_ROOT / ACT_CACHE_ROOT；
// POSIX（opendir/stat/rename）路径用 ACT_FS_ROOT / ACT_CACHE_FS_ROOT。
#define ACT_DIR           "/.act.data"
#define ACT_CACHE_DIR     "/.act.data/cache"
#define ACT_ROOT          "/.act.data/"
#define ACT_CACHE_ROOT    "/.act.data/cache/"
#define ACT_FS_ROOT       SD_MOUNT "/.act.data"
#define ACT_CACHE_FS_ROOT SD_MOUNT "/.act.data/cache"

// ---- 音频 ES8311 / I2S（见官方 board_cfg.h 的 S3_ePaper_1_54）----
#define PIN_AUDIO_PWR 42   // 音频电源，低电平开、高电平关
#define PIN_PA_CTRL   46   // 功放使能，高电平开
#define PIN_I2S_BCLK  15
#define PIN_I2S_WS    38
#define PIN_I2S_DOUT  45
#define PIN_I2S_DIN   16
#define PIN_I2S_MCLK  14

// ---- 时区 ----
// 系统 epoch 始终存 UTC；localtime 按此时区换算显示。TOTP 用 UTC，不受影响。
#define TZ_INFO       "CST-8"

// ---- 触摸坐标修正（不同批次可能方向不同，改这三个宏即可）----
#define TOUCH_SWAP_XY  0
#define TOUCH_INVERT_X 0
#define TOUCH_INVERT_Y 0

// ---- 布局 / 交互参数 ----
#define PWR_LONG_MS   1500   // PWR 长按关机时间
#define BOOT_LONG_MS  800    // BOOT 长按（输入模式下提交/发送）
#define KEY_DBL_MS    420    // 按键双击判定窗口
#define PIN_LEN       4      // Authenticator 密码位数

// ---- 屏保 / 深度睡眠 ----
#define SCREENSAVER_IDLE_MS (60UL * 1000UL)   // 无操作 60s 进入屏保
#define SCREENSAVER_DIM_AFTER_SLEEP 0         // 保留

// ---- 网络素材（图标包 / API 端点，均强制 HTTPS）----
// 图标包由 tools/gen_icons.py 从 Tabler Icons 下载并光栅化生成（42*2000=8400 字节）
#define ICON_PACK_URL "https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/tools/iconpack/icons.bin"
