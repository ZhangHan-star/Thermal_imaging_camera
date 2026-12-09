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

  * 实时采集热成像数据、使用插值算法扩大图像并显示到屏幕（32×24 → 272×204，约 **6 fps**）
  * 多种色彩映射函数（冷热色调 / 铁红 / 灰度），右侧带竖向温度色标
  * 8 个按键：摇杆（左/按下/右）+ 五向（↑→中↓←），切换配色、保存图像、进入校时
  * 可在机器上直接校准 RTC 时间（长按摇杆 2 秒进入），不需要重新烧程序
  * 顶部状态栏显示时间、中心点温度、画面最高/最低温；底部显示日期、当前配色与帧率
  * 图像中心有十字准星，准星对准的位置就是中心点温度的取样点
  * 坏点校正 + 孤立尖峰抑制，消除偶发的单像素异常点
  * 可将当前图像存储至FLASH，文件带真实的拍摄时间（年月日时分）
  * PC可以直接以U盘形式读取FLASH
  * 时钟芯片可以显示时间
  * IP5306实现电源管理

## 🚧目前已知存在的问题和未添加的功能

  * ~~连接PC时，读取和写入图像可能会产生冲突导致错误~~（`5255c98`：U 盘连接期间禁止保存）
  * ~~保存的bmp文件最左侧会有一列错误数据~~（`93ed52f`：BMP 头写了 70 字节却把 `bfOffBits` 写死 54，解码器提前 8 个像素开始读）
  * ~~部分像素偶现错误数据~~（`fd95492` / `0e0f0ab` / `4c74e89`：坏点校正、尖峰抑制，以及插值越界读修复）
  * ~~保存的文件添加保存时间~~（`4456eb2`：`get_fattime()` 改用 DS3231 时间）
  * 帧率停在 6 fps 左右，**这是硬件限制**：STM32F407 的 I2C 最高只有 400 kHz
    （参考手册 RM0090，没有 Fast-mode Plus），读一帧 1664 字节要 37 ms；
    而 MLX90640 的刷新率再往上只能到 32 Hz，此时 31.25 ms 的周期已经比 37 ms 的读取还短

## 🔌硬件设计

  * STM32F407VET6 单片机
  * MLX90640 热成像传感器
  * W25Q64 存储芯片
  * IP5306 电源管理
  * DS3231 时钟芯片
  * ST7789 屏幕驱动

## 💻软件环境

> 2025-12 起，主开发环境迁移到 **STM32CubeIDE**；早期的 Keil5 / VS Code+EIDE 工程（`MDK-ARM/`）已移除，需要的话可从 git 历史里找回。

  * **STM32CubeIDE** —— 主开发环境，工程位于 `STM32CubeIDE/`
  * **STM32CubeMX 6.19.0 + STM32Cube FW_F4 V1.28.3** —— 用于生成外设初始化代码
  * Keil5 / VS Code+EIDE —— 早期用过，工程已随 `MDK-ARM/` 一起移除（2025-12）

### 构建步骤

  1. STM32CubeIDE：`File ▸ Open Projects from File System…`，选择 `STM32CubeIDE/` 目录。
  2. `Project ▸ Build Project` 编译，产物在 `STM32CubeIDE/Debug/`（已被 `.gitignore` 忽略）。
  3. 栈 `0x1000`、堆 `0x2000`，与原来的 Keil 工程保持一致。
  4. Debug 配置的优化等级已改为 **`-O2`**（CubeMX 默认是 `-O0`）。
     回到 `-O0` 调试时帧率会掉到 4 fps 左右，属正常现象；要精确单步再临时改回去。
  5. ⚠️ 若用 CubeMX 重新生成代码，请确认以下三处（都被覆盖过一次）：

     * **`Core/Src/main.c`**：`MX_USB_DEVICE_Init()` 会被加回外设初始化块，此时它
       早于 `MX_SPI2_Init()`，且与 USER CODE 2 里的调用重复 → **必须删掉**，
       否则主机会把 U 盘认成“请插入磁盘”。
     * **`FATFS/App/fatfs.c`**：CubeMX 的 fatfs.c 模板**没有** `USER CODE BEGIN Includes`
       块，所以 `#include "DS3231.h"` 放在 `USER CODE BEGIN Variables` 里。
     * **`Core/Src/stm32f4xx_it.c`**：`#include "coreapp.h"` 必须放在
       `USER CODE BEGIN Includes` 里（放外面会被删，导致 `btn_scan_isr` 隐式声明）。

## 📕使用说明

### 基本操作

  1. 单击按键即可启动，初始化完成后自动开始读取数据和显示。
  2. 双击按键即可关闭。
  3. 中心按键按下即可保存图像。
  4. c口连接电源即可充电，连接至PC可以识别到U盘，能够管理保存的图像。
  5. 屏幕布局：顶部是时间、中心点温度、画面最高/最低温；右侧是竖向温度色标；
     底部是日期、当前配色和帧率；中间的十字准星对准哪里，顶部显示的就是哪里的温度。

  6. **校时**：长按摇杆 2 秒进入（短按无反应，防误触）。五向左右选字段、上下改
     数值、中键写入并退出。改过月份/年份后日期会自动夹紧（3/31 改成 2 月 → 2/28 或 2/29）。
  7. **U 盘模式**：插上 PC 后 U 盘可用，但这期间按保存只会提示 `USB MODE / SAVE DISABLED`
     —— MSC 下主机的驱动缓存里存着 FAT/目录扇区，设备侧再写同一个文件系统会让两边不一致。

### 按键

| 按键 | 普通模式 | 校时模式 |
|---|---|---|
| 摇杆 ←/→ | 切换配色方案 | — |
| **摇杆 按下（长按 2 秒）** | **进入校时** | 取消（不写入） |
| 五向 中键 | 保存图像 | **保存并退出** |
| 五向 ←/→ | — | 选择字段（年→月→日→时→分→秒） |
| 五向 ↑/↓ | — | 改数值（按住可连发） |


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

**开发环境**
  * `95fe1ce` 开发环境迁移：MDK-ARM → **STM32CubeIDE**，CubeMX 6.12.0 → 6.19.0，FW_F4 V1.28.1 → V1.28.3
  * 栈大小恢复为原值 `0x1000`（迁移过程中被 CubeMX 改成了 `0x2000`）
  * `55a7c67` Readme 同步新的开发环境
  * `d201baa` `.gitignore` 重写：区分必须入库的工程文件与可再生成的构建产物
  * Debug 配置的编译优化等级改为 `-O2`

**USB / 文件系统**
  * `5255c98` 修复 USB MSC 存储层问题：
    * `STORAGE_BLK_NBR` / `STORAGE_BLK_SIZ` 重复定义 → 改用 `#undef` 覆盖，消除重定义告警
    * 读写失败被吞掉（永远返回 `USBD_OK`）→ 校验参数并向上报告错误，主机会得到读写故障
    * 就绪判定写死 `W25Q64(0x4017)` → 改为判断驱动是否初始化成功，兼容其它容量
    * 补充越界、空指针、介质未就绪保护，避免访问尚未初始化的 SPI
  * USB 改为在 W25Qxx 与 FatFs 就绪之后启动，避免开机时 U 盘被识别成"未插入磁盘"
  * 保存图片时检查 U 盘连接状态，连接期间禁止写 Flash（消除读写冲突）
  * `4456eb2` FAT 时间戳改用 DS3231 时间；文件名从 `%2d%2d%2d.bmp` 改为补零的 `HHMMSS.bmp`

**图像质量**
  * `fd95492` 增加坏点/离群点校正；修正双子页合并的冷启动与 min/max 统计
    （原来第一个像素若恰为最小值会走 max 分支，`min_temp` 停在初值，整幅伪彩错乱）
  * `0e0f0ab` 抑制孤立单像素温度尖峰，避免一个亮点把整幅色阶拉偏
  * `1e1e2bb` 两个子页成对读取，消除相机移动时的棋盘状撕裂；刷新率提到 16 Hz；
    按画面运动自适应在"合并图 / 单子页重建图"之间切换；修掉 EE 读取失败时
    卡死在参数解析循环的问题
  * `4c74e89` 修复图像**最底一行**出现黑白/洋红碎线段：插值落点正好等于最后一个
    采样点时，`arm_bilinear_interp_f32()` 仍会去读下一行，越界读到 `image_data`
    的 RGB565 位模式（按 float 解释可达 1e34 量级）

**界面**
  * `4c74e89` 界面重做：顶部状态栏（时间 / 中心点温度 / MAX / MIN）、右侧竖向温度色标、
    底部状态栏（日期 / 配色 / fps）、图像中心十字准星（3 px 白 + 1 px 黑描边）
  * 修正原来 MIN 行放在 y=12、7×10 字体占到 y=21 被图像盖掉 2 行像素的问题

**显示性能**
  * `93ed52f` 修复保存的 BMP 最左一列错位（头部实际 70 字节，`bfOffBits` 却写死 54，
    解码器提前 16 字节 = 8 个像素开始读，每行左侧读到上一行末尾的数据）
  * `389b24b` 帧率 **4 → 6 fps**（251 → 166 ms/帧）：
    * 插值坐标预计算成表，内层循环不再有函数调用（原来每帧 55488 次 `arm_bilinear_interp_f32()`）
    * 双线性插值内联手写；归一化从"每像素一次浮点除法"改为乘预计算倒数
    * 调色板改为 256 级查找表，仅在配色方案切换时重建
    * `ST7789_WriteChar` 整个字符拼进缓冲一次性发送
      （原来每像素一次 SPI，一个 7×10 字符就是 70 次调用，一帧约 28 ms）
    * 字节序回换只在保存 BMP 时执行

**界面与交互**
  * `a9e85d8` 重做开机画面：16x26 标题 + 逐格推进的进度条 + 分步状态，开机时间 2.2 s → 1.5 s；
    同时用背光门控（复位到画面画好之前关背光）彻底消掉开机闪屏
  * `9af3ddb` 保存时弹居中提示框（SAVING... / SAVED / SAVE FAILED / USB MODE），
    U 盘连接期间禁止保存
  * `6250ff8` 8 键操作 + 校时界面（长按摇杆 2 秒进入）

**工程清理**
  * 删除 `MDK-ARM/`（旧 Keil5 + VS Code+EIDE 工程，含一份重复的 CMSIS 头文件）：
    CubeIDE 有自己的启动文件（`STM32CubeIDE/Application/User/Startup/`），不再依赖它
  * `.gitignore` 同步去掉 Keil 专有规则（`Objects/` `Listings/` `*.uvguix.*`）

**健壮性**
  * `9af3ddb` 栈 `0x1000` → `0x1800`（MLX90640 的 `ExtractAlphaParameters()` 单帧就要 3408 B，
    原来 4 KB 只剩 320 B 余量）；帧合理性检查前移到运动估计之前；
    按键改边沿触发（原来按住不放会连续触发：按住摇杆 1 秒连切 6 次配色、按住中键连存 6 张图）
  * `6250ff8` 按键扫描搬进 SysTick（1 kHz）：主循环 6 fps 下短按有 40% 概率漏检

### 性能现状

| 环节 | 耗时 | 说明 |
|---|---|---|
| 读两个子页 | ~136 ms | 400 kHz I2C（F407 上限）：75 ms 传输 + 约 50 ms 等下一个子页 |
| 处理 | ~12 ms | 坏点 / 尖峰 / 运动估计 / min-max / 垂直翻转 |
| 渲染 + 刷屏 | ~18 ms | 插值 + 111 KB SPI 传输（42 MHz） |
| **合计** | **~166 ms** | **6 fps**（16 Hz 刷新率下的理论上限为 8 fps） |

## 致谢

感谢以下项目的开源代码和技术支持，为本项目的开发提供了诸多思路与参考：

  * [红外热成像仪](https://oshwhub.com/qlexcel/xuan-zhuai)
  * [MLX90640热成像仪](https://oshwhub.com/sjj12345/mlx90640-re-cheng-xiang-yi)
  * [ST7789-STM32](https://github.com/Floyd-Fish/ST7789-STM32)
  * [stm32-w25qxx](https://github.com/lbthomsen/stm32-w25qxx)

## 联系方式

如果你对该项目有任何疑问或建议，欢迎通过以下方式与我们联系：

  * **GitHub 项目主页** ：[[Thermal_imaging_camera](https://github.com/ZhangHan-star/Thermal_imaging_camera)]
