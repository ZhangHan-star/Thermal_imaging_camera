<div align="center">

<img src="readme-img/img1.jpg"/>

# 热成像相机📷


![GitHub Repo stars](https://img.shields.io/github/stars/ZhangHan-star/Thermal_imaging_camera)
![GitHub forks](https://img.shields.io/github/forks/ZhangHan-star/Thermal_imaging_camera)
![GitHub last commit](https://img.shields.io/github/last-commit/ZhangHan-star/Thermal_imaging_camera)
![GitHub License](https://img.shields.io/github/license/ZhangHan-star/Thermal_imaging_camera)


</div>

## 🔍项目简介

该项目是一个基于STM32、MLX90640的热成像相机项目，采用STM32F407VET6主控芯片，MLX90640热成像传感器、W25Q64存储芯片。

---

## 🎮功能特性

  * 实时采集热成像数据、使用插值算法扩大图像并显示到屏幕
  * 多种色彩映射函数
  * 可将当前图像存储至FLASH
  * PC可以直接以U盘形式读取FLASH
  * 时钟芯片可以显示时间【可以添加文件写入时间，还没实现】
  * IP5306实现电源管理

## 🚧目前已知存在的问题和未添加的功能

  * ~~连接PC时，读取和写入图像可能会产生冲突导致错误~~（已在 `dev/cubeide-migration` 修复：U 盘连接期间禁止保存）
  * 保存的bmp文件最左侧会有一列错误数据
  * 部分像素偶现错误数据，暂未处理
  * 保存的文件添加保存时间
  * 没有调整时钟芯片内部时间的程序逻辑，只能通过手动编译下载新程序修改

## 🔌硬件设计

  * STM32F407VET6 单片机
  * MLX90640 热成像传感器
  * W25Q64 存储芯片
  * IP5306 电源管理
  * DS3231 时钟芯片
  * ST7789 屏幕驱动

## 💻软件环境

> 2025-12 起，**主开发环境已迁移到 STM32CubeIDE**；MDK-ARM 工程保留但不再维护（见文末“更新记录”）。

  * **STM32CubeIDE** —— 主开发环境，工程位于 `STM32CubeIDE/`
  * **STM32CubeMX 6.19.0 + STM32Cube FW_F4 V1.28.3** —— 用于生成外设初始化代码
  * Keil5 / VScode+EIDE —— 早期使用的构建方式，工程位于 `MDK-ARM/`

### 构建步骤

  1. STM32CubeIDE：`File ▸ Open Projects from File System…`，选择 `STM32CubeIDE/` 目录。
  2. `Project ▸ Build Project` 编译，产物在 `STM32CubeIDE/Debug/`（已被 `.gitignore` 忽略）。
  3. 栈 `0x1000`、堆 `0x2000`，与原来的 Keil 工程保持一致。
  4. ⚠️ 若用 CubeMX 重新生成代码，请确认 `MX_USB_DEVICE_Init()` 没有被重新放回外设初始化块
     —— 本工程要求它在 W25Qxx 与 FatFs 就绪之后才调用。

## 📕使用说明

### 基本操作

  1. 单击按键即可启动，初始化完成后自动开始读取数据和显示。
  2. 双击按键即可关闭。
  3. 中心按键按下即可保存图像。
  4. c口连接电源即可充电，连接至PC可以识别到U盘，能够管理保存的图像。
  5. 拨盘左右拨动可以切换色彩映射方案。

<img src="readme-img/img2.jpg" title="img2"/>　
<img src="readme-img/img3.jpg" title="铁红色"/>　
<img src="readme-img/img4.jpg" title="冷热色调"/>　
<img src="readme-img/img5.png" title="PC"/>　

## 项目目录结构

```
thermal_camera/
├── README.md                  # 项目说明文档
├── Thermal...camera.ioc       # CubeMX生成的IOC文件
├── APP                        # 主任务【包含图像读取插值显示保存】
├── BSP                        # 各类芯片驱动
|    ├── DS3231                # DS3231时钟芯片驱动
|    ├── MLX90640              # MLX90640热成像传感器驱动
|    ├── ST7789                # ST7789屏幕驱动
|    └── W25Q64                # W25Q64存储芯片驱动
└── ...                        # STM32固定结构
```

## 🧾更新记录

### `dev/cubeide-migration` 分支（2025-12）

  * 开发环境迁移：MDK-ARM → **STM32CubeIDE**，CubeMX 6.12.0 → 6.19.0，FW_F4 V1.28.1 → V1.28.3
  * 栈大小恢复为原值 `0x1000`（迁移过程中被 CubeMX 改成了 `0x2000`）
  * 修复 USB MSC 存储层问题：
    * `STORAGE_BLK_NBR` / `STORAGE_BLK_SIZ` 重复定义 → 改用 `#undef` 覆盖，消除重定义告警
    * 读写失败被吞掉（永远返回 `USBD_OK`）→ 校验参数并向上报告错误，主机会得到读写故障
    * 就绪判定写死 `W25Q64(0x4017)` → 改为判断驱动是否初始化成功，兼容其它容量
    * 补充越界、空指针、介质未就绪保护，避免访问尚未初始化的 SPI
  * USB 改为在 W25Qxx 与 FatFs 就绪之后启动，避免开机时 U 盘被识别成“未插入磁盘”
  * 保存图片时检查 U 盘连接状态，连接期间禁止写 Flash（消除读写冲突）
  * `.gitignore` 重写：区分必须入库的工程文件与可再生成的构建产物

## 致谢

感谢以下项目的开源代码和技术支持，为本项目的开发提供了诸多思路与参考：

  * [红外热成像仪](https://oshwhub.com/qlexcel/xuan-zhuai)
  * [MLX90640热成像仪](https://oshwhub.com/sjj12345/mlx90640-re-cheng-xiang-yi)
  * [ST7789-STM32](https://github.com/Floyd-Fish/ST7789-STM32)
  * [stm32-w25qxx](https://github.com/lbthomsen/stm32-w25qxx)

## 联系方式

如果你对该项目有任何疑问或建议，欢迎通过以下方式与我们联系：

  * **GitHub 项目主页** ：[[Thermal_imaging_camera](https://github.com/ZhangHan-star/Thermal_imaging_camera)]
