# Caogen SuperMini

草根的 ESP32-S3 SuperMini 小智机器人专用板型。这个目录不修改官方
`bread-compact-wifi` 板型，也不再让 CI 在每次编译时覆盖别人的 `config.h`。

当前是 clean 重写的第一阶段：基础板级（OLED、音频、BOOT 键）+
不联网音频自检。触摸、红外、舵机和表情模块会在后续提交里逐个迁入。

## 硬件

| 模块 | 引脚 | 说明 |
| --- | --- | --- |
| 主控 | ESP32-S3 SuperMini | 4MB Flash，无 PSRAM |
| OLED | SH1106 128x64，I2C | SDA=GP8，SCL=GP9，地址 0x3C，3.3V |
| INMP441 麦克风 | SCK=GP12，WS=GP13，SD=GP3 | L/R=GND（左声道），3.3V |
| MAX98357A 功放 | BCLK=GP12，LRC=GP13，DIN=GP11 | 5V，和麦克风共用 BCLK/WS |
| TTP223 触摸 | GP2 | 高电平有效，3.3V |
| 红外避障 | 左=GP5，右=GP4 | 遮挡=高电平，3.3V |
| 舵机 | yaw=GP7，pitch=GP6 | 外部 5V 供电，和主板共地 |
| BOOT 键 | GP0 | 单击切对话/打断；开机时用于配网 |
| 板载 LED | GP48 | |

注意：舵机不要从 ESP32 的 3V3 引脚取电，用外部 5V 并共地。
INMP441 和 MAX98357A 共用 BCLK/WS，所以输入、输出采样率都固定为 16 kHz；
服务端 TTS 为 24 kHz 时会有一条 resampling 警告，暂时保留。

## 编译

```bash
source "$IDF_PATH/export.sh"

# 正常固件
python scripts/build.py caogen-supermini \
  --name caogen-supermini \
  --language zh-CN \
  --wake-word disabled

# 音频自检固件（开机不联网，先测麦克风/喇叭）
python scripts/build.py caogen-supermini \
  --name caogen-supermini-audio-selftest \
  --language zh-CN \
  --wake-word disabled
```

GitHub Actions 里新增了 `Build Caogen SuperMini Firmware` 工作流，会同时编译
这两个变体并发布到 Release `caogen-supermini-latest`：

- `caogen-supermini-merged.bin`：整包，烧到 0x0
- `caogen-supermini-app.bin`：只烧 app 分区，保留 NVS/WiFi
- `caogen-supermini-audio-selftest-merged.bin`
- `caogen-supermini-audio-selftest-app.bin`

## 烧录

只更新 app（保留 NVS）：

```bash
esptool --chip esp32s3 --port COM8 --baud 921600 \
  write_flash 0x10000 caogen-supermini-app.bin
```

完整刷写（会清掉旧配置，需要重新配网）：

```bash
esptool --chip esp32s3 --port COM8 --baud 921600 \
  write_flash 0x0 caogen-supermini-merged.bin
```

串口 115200。抓日志时不要动 DTR/RTS。

## 音频自检怎么用

烧 `caogen-supermini-audio-selftest-app.bin` 到 0x10000，上电后不依赖 Wi-Fi，
串口会看到 `[SuperMiniSelfTest]` 开头的日志（直接看 `SuperMiniSelfTest`）：

1. 先测 INMP441：按立体声读 32 位原始数据，打印左右声道均值、非零计数。
2. 再测 MAX98357A：播放两声 660 Hz 哔声。
3. 自检结束后继续正常启动；它只用来看硬件，不要当日常固件。

判断方法：

- `mic result: LEFT channel has data`：麦克风正常，数据在左声道
  （L/R 接 GND 的正确结果）。
- `mic result: RIGHT channel has data`：L/R 没真正接地，或模块声道接反了。
- `no usable data on either channel`：查 INMP441 的 VDD/GND/L/R、SD→GP3、
  SCK=GP12、WS=GP13 和模块本身。
- 没有哔声：查 MAX98357A 的 5V、扬声器、SD/使能脚和 DIN→GP11。

## 当前状态

- 正常变体目前只有基础板级和官方小智核心；旧 `main` 分支上的触摸、红外、
  舵机、表情功能还没有迁进来，先不要拿它当日常固件。
- 下一步：把触摸、红外、舵机、表情/情感控制器整理成板级模块，
  通过通用的 Board 事件接口接入，不再在 `application.cc` 里写板型专属调用。
