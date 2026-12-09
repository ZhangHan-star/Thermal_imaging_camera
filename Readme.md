<div align="center">

<img src="readme-img/img1.jpg"/>

# 热成像相机📷


![GitHub Repo stars](https://img.shields.io/github/stars/ZhangHan-star/Thermal_imaging_camera)
![GitHub forks](https://img.shields.io/github/forks/ZhangHan-star/Thermal_imaging_camera)
![GitHub last commit](https://img.shields.io/github/last-commit/ZhangHan-star/Thermal_imaging_camera)
![GitHub License](https://img.shields.io/github/license/ZhangHan-star/Thermal_imaging_camera)


</div>

## 🔍项目简介

基于 STM32F407VET6 与 MLX90640 的便携式热成像相机。32×24 的红外阵列数据经双线性插值放大到
272×204，按伪彩映射渲染到 320×240 的 ST7789 屏幕；画面可保存为 BMP 写入板载 8 MB Flash，
插上 USB 后以 U 盘形式在 PC 上导出。

整机用 8 个按键操作，可直接在机器上校准 RTC 时间。

---

## 🎮功能特性

**显示**

  * 实时热成像显示，约 6 fps（32×24 插值到 272×204）
  * 三种伪彩：冷热色调 / 铁红 / 灰度，右侧配竖向温度色标
  * 顶部状态栏：时间、中心点温度、画面最高/最低温度
  * 底部状态栏：日期、当前配色、帧率
  * 图像中心十字准星，准星所在位置即中心点温度的取样点
  * 开机画面：标题、分步进度条、硬件信息

**画质**

  * 坏点 / 离群点校正
  * 孤立单像素尖峰抑制（热目标边缘上的点不会被误判）
  * 相机移动时切换到“单子页重建图”，整幅画面取自同一时刻
  * 整帧平均温度突跳超过 15 ℃ 的一帧直接丢弃，屏幕保持上一帧

**存储与连接**

  * 五向中键把当前画面存成 272×204、16 位 BI_BITFIELDS 的 BMP，文件名 `HHMMSS.bmp`，
    文件时间取自 DS3231
  * 板载 W25Q64（8 MB）由 FatFs 管理，通过 USB MSC 以 U 盘形式挂载
  * USB 挂载期间不写 Flash，U 盘由主机独占

**操作**

  * 摇杆左右切换配色，五向中键保存
  * 长按摇杆 2 秒进入校时界面，用五向键逐项编辑

## 🔌硬件设计

  * STM32F407VET6 单片机（168 MHz）
  * MLX90640 热成像传感器（32×24，I2C）
  * ST7789 屏幕驱动（320×240，SPI）
  * W25Q64 存储芯片（8 MB，SPI）
  * DS3231 时钟芯片（I2C）
  * IP5306 电源管理（硬件实现，无软件驱动）

## 💻软件环境

  * **STM32CubeIDE** —— 工程位于 `STM32CubeIDE/`
  * **STM32CubeMX 6.19.0 + STM32Cube FW_F4 V1.28.3** —— 生成外设初始化代码

### 构建

  1. `File ▸ Open Projects from File System…`，选择 `STM32CubeIDE/` 目录
  2. `Project ▸ Build Project` 编译，产物在 `STM32CubeIDE/Debug/`（已被 `.gitignore` 忽略）

### 关键参数

| 项目 | 配置 |
|---|---|
| 系统时钟 | 168 MHz（HSE 12 MHz） |
| 显示 | ST7789 320×240，SPI1 42 MHz + DMA |
| 传感器 | MLX90640，I2C2 400 kHz，刷新率 16 Hz |
| 时钟 | DS3231，I2C1 100 kHz |
| 存储 | W25Q64 8 MB，SPI2 + FatFs |
| USB | OTG_FS 全速，MSC 类 |
| 编译优化 | `-O2`（Debug 配置） |
| 栈 / 堆 | `0x1800` / `0x2000`（`.ioc` 与链接脚本一致） |

### 资源占用

| 区域 | 占用 |
|---|---|
| Flash | 81.8 KB / 512 KB（16%） |
| RAM | 102.0 KB / 128 KB（80%，含 8 KB 堆与 6 KB 栈） |

### CubeMX 相关约束

以下内容必须位于 `USER CODE` 块内：

  * `Core/Src/main.c` —— USB 设备栈在 `USER CODE 2` 里启动（此时 W25Qxx 与 FatFs 已就绪），
    外设初始化块中不调用 `MX_USB_DEVICE_Init()`
  * `FATFS/App/fatfs.c` —— `#include "DS3231.h"` 放在 `USER CODE BEGIN Variables`
    （该文件的模板没有 Includes 块）
  * `Core/Src/stm32f4xx_it.c` —— `#include "coreapp.h"` 放在 `USER CODE BEGIN Includes`，
    `SysTick_Handler` 中调用按键扫描

## 📕使用说明

### 屏幕布局

```
┌──────────────────────────────────────┐
│ 22:31:07   C 33.8        MAX 35.0    │  状态栏 y=0..19
│                          MIN 15.5    │
├────────────────────────────┬─────────┤
│                            │   35    │
│         热成像画面          │  ▓▓▓▓   │  图像 x=0..271, y=20..223
│          272×204           │  ▓▓▓▓   │  色标 x=280..291
│             ✛              │  ▓▓▓▓   │
│                            │   16    │
├────────────────────────────┴─────────┤
│ 12-09  COLD                   6fps   │  底部栏 y=228
└──────────────────────────────────────┘
```

### 按键

| 按键 | 普通模式 | 校时模式 |
|---|---|---|
| 摇杆 ← / → | 切换配色 | — |
| 摇杆 按下（长按 2 秒） | 进入校时 | 取消，不写入 |
| 五向 中键 | 保存画面 | 保存并退出 |
| 五向 ← / → | — | 选择字段 |
| 五向 ↑ / ↓ | — | 调整数值（按住连发） |

按键在 `SysTick`（1 kHz）中扫描，短按、长按、连发均可识别。

### 保存与导出

  1. 按五向中键保存，屏幕中央显示提示框（`SAVING...` → `SAVED`）
  2. 用 USB-C 连接 PC，设备以 U 盘形式出现，可直接拷贝或删除 BMP
  3. U 盘挂载期间按保存只显示 `USB MODE / SAVE DISABLED`，不写 Flash

### 校时

长按摇杆 2 秒进入，短按无响应。五向左右选字段（年→月→日→时→分→秒），
上下调整数值，中键写入并退出，摇杆按下取消。调整过年/月后，日期按当月天数夹紧。

<img src="readme-img/img2.jpg" title="img2"/>　
<img src="readme-img/img3.jpg" title="铁红色"/>　
<img src="readme-img/img4.jpg" title="冷热色调"/>　
<img src="readme-img/img5.png" title="PC"/>　

## 项目目录结构

```
Thermal_imaging_camera/
├── APP/                应用层：采集、插值、显示、保存、按键、校时
├── Bsp/                板级驱动
│   ├── DS3231/         实时时钟
│   ├── MLX90640/       红外阵列传感器（Melexis 官方 API）
│   ├── ST7789/         显示屏驱动与位图字体
│   └── W25Qxx/         SPI Flash
├── Core/               CubeMX 生成的外设初始化与中断
├── Drivers/            STM32F4 HAL 与 CMSIS
├── FATFS/              FatFs 与磁盘 I/O
├── Middlewares/        ST USB 设备库（MSC 类）
├── USB_DEVICE/         USB 设备配置与 MSC 存储适配
├── STM32CubeIDE/       工程文件、启动文件、链接脚本
├── Thermal_imaging_camera.ioc
└── Readme.md
```

## 🧩实现说明

**采集**：MLX90640 的一幅完整图像由两个子页交替测量得到。主循环连续读取两个子页后合并，
若两次读到同一个子页则重读。刷新率 16 Hz 时子页间隔 62.5 ms。

**插值**：屏幕每一列/行对应的源像素下标与小数权重在初始化时算好
（`x_idx` / `x_frac` / `y_idx` / `y_frac`），主循环查表做双线性插值，
坐标不超过最后一个采样点（留 0.01 余量）。

**伪彩**：`Gray16ToRGB565()` 的结果缓存成 256 级查找表，配色切换时重建；
归一化使用 `65535/(max-min)` 的预计算倒数。

**刷屏**：画面按 4 段（每段 51 行）渲染进 `image_data` 后逐段 DMA 送出。

**帧预算**（约 166 ms/帧）：

| 环节 | 耗时 |
|---|---|
| 读两个子页（含等待子页） | ~136 ms |
| 处理（校正、统计、翻转） | ~12 ms |
| 渲染与刷屏 | ~18 ms |

## ⚠️已知限制

  * **帧率约 6 fps**：STM32F407 的 I2C 最高 400 kHz（RM0090，无 Fast-mode Plus），
    读一帧 1664 字节约 37 ms；MLX90640 在 16 Hz 下单子页间隔 62.5 ms，
    两个子页才构成一幅完整图像，完整图像的理论上限为 8 fps
  * **USB 挂载期间不能保存**：MSC 下主机缓存着 FAT 与目录扇区，
    设备侧写同一个文件系统会让两边不一致
  * **文件名只含时分秒**（`HHMMSS.bmp`，8.3 短名），跨天可能重名
  * 五向键的 ← → ↑ ↓ 在普通模式下未分配功能

## 📷实拍

<img src="readme-img/img6.jpg" title="开机画面"/>　
<img src="readme-img/img7.jpg" title="校时界面"/>　

## 致谢

感谢以下项目的开源代码和技术支持：

  * [红外热成像仪](https://oshwhub.com/qlexcel/xuan-zhuai)
  * [MLX90640热成像仪](https://oshwhub.com/sjj12345/mlx90640-re-cheng-xiang-yi)
  * [ST7789-STM32](https://github.com/Floyd-Fish/ST7789-STM32)
  * [stm32-w25qxx](https://github.com/lbthomsen/stm32-w25qxx)

## 联系方式

  * **GitHub 项目主页** ：[[Thermal_imaging_camera](https://github.com/ZhangHan-star/Thermal_imaging_camera)]
  * **立创开源硬件平台** ：[[热成像相机](https://oshwhub.com/star.deer/re-cheng-xiang-xiang-ji)]
