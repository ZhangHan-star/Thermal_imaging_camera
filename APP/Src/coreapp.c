/**
 * @file coreapp.c
 * @author 星痕迷鹿 (ZhangHan8233@outlook.com)
 * @brief 核心任务c文件
 * @version 0.1
 * @date 2025-03-07
 *
 * @copyright Copyright (c) 2025
 *
 */

#include "coreapp.h"
#include "stdio.h"
#include "string.h"
#include "fatfs.h"
#include "i2c.h"

#include "st7789.h"
#include "MLX90640_API.h"
#include "DS3231.h"
#include "bmp.h"
#include "usbd_storage_if.h"

#include "dsp/interpolation_functions.h"

#define DEF_SEG 4    // 插值图像分割显示到屏幕的份数
#define DEF_MAG 85   // 插值放大倍数（乘以10）
#define RAW_WIDTH 32
#define RAW_HEIGHT 24
#define IMAGE_WIDTH 272  // 插值后图像宽度
#define IMAGE_HEIGHT 204 // 插值后图像高度
#define INTERP_COEFF_W (IMAGE_WIDTH-1)/(RAW_WIDTH-1)
#define INTERP_COEFF_H (IMAGE_HEIGHT-1)/(RAW_HEIGHT-1)
/* 插值落点上限：留 0.01 的余量。
 * arm_bilinear_interp_f32() 在落点正好等于最后一个采样点(31 / 23)时，仍会去读
 * "下一个采样点"(yIndex+1 行)，越出 temp[768] 读到 image_data 的 RGB565 位模式，
 * 被当成 float 解释后可达 1e34 量级 —— 即使权重只有 1e-6 也足以让画面炸掉。
 * 表现为图像最底行出现黑白/洋红相间的碎线段。 */
#define INTERP_XMAX ((float)(RAW_WIDTH  - 1) - 0.01f)
#define INTERP_YMAX ((float)(RAW_HEIGHT - 1) - 0.01f)

#if (IMAGE_WIDTH * 10 / RAW_WIDTH != DEF_MAG) || (IMAGE_HEIGHT * 10 / RAW_HEIGHT != DEF_MAG)
#error "IMAGE_WIDTH/RAW_WIDTH or IMAGE_HEIGHT/RAW_HEIGHT does not match DEF_MAG"
#endif

#if IMAGE_HEIGHT % DEF_SEG != 0
#error "IMAGE_HEIGHT must be divisible by DEF_SEG"
#endif

/* 单像素尖峰抑制阈值（℃）。
 * 传感器本身噪声只有 0.1 K 量级；如果出现"几度到几十度、且只占一个像素"的孤立点，
 * 通常来自 I2C 传输误码（MLX90640 没有 CRC，1664 字节里翻一位就是垃圾数据）
 * 或未列入 EEPROM 坏点表的异常像素。真正的热目标至少占 2 个相邻像素，
 * 不会被这个判据误伤。按需调整；设成 1e9f 等于关闭该功能。 */
#define SPIKE_LIMIT_C 5.0f

/* 运动自适应阈值。
 * 判据取"当前子页 384 个像素里，变化超过 MOTION_PIX_C 的像素占比"，
 * 比用平均变化更灵敏：局部运动不会被 384 个静止像素稀释。
 * 实测（仿真）：静止噪声 0%，平移 1 列约 3%，平移 4 列约 12%。
 * 超过 HI 切到"单子页重建图"，低于 LO 切回"两子页合并图"，两者之间保持（滞回）。 */
#define MOTION_PIX_C  1.5f   /* 单像素变化超过此值才算"在动"（℃） */
#define MOTION_HI_PCT 5.0f   /* 超过 5% 的像素在动 -> 判为移动 */
#define MOTION_LO_PCT 2.0f   /* 低于 2% -> 判为静止 */
/* 注意：现在是"整幅图 vs 上一幅图"、间隔 125 ms 统计，比早先"同一个子页隔 250 ms"
 * 的统计更灵敏；实测静止噪声约 0%，手持平移通常 5~25%。画面撕裂还在就往小调。 */

/* 显示模式开关（方便 A/B 对比）：
 * 1 = 运动自适应：静止用两子页合并图（细节最好），移动时切到单子页重建图（不撕裂）；
 * 0 = 始终用单子页重建图：任何情况下都不撕裂，但画面整体偏软。 */
#define MOTION_ADAPTIVE 1

/* 传感器刷新率（0~7 对应每子页 0.5 / 1 / 2 / 4 / 8 / 16 / 32 / 64 Hz）。
 * MLX90640 一幅图分成两个子页交替测量，所以"完整图像"的速率是它的一半：
 *    4 ( 8 Hz) -> 子页周期 125 ms
 *    5 (16 Hz) -> 子页周期  62.5 ms   <- 当前值
 *    6 (32 Hz) -> 子页周期 31.25 ms   <- 需要 I2C 1 MHz 才能用
 *
 * 读一帧 1664 字节：400 kHz = 37.4 ms，1 MHz = 15 ms。
 * 现在 I2C2 是 400 kHz，37.4 ms > 32 Hz 的 31.25 ms 周期，读不完会撕裂，所以只能是 5。
 * 等 CubeMX 里把 I2C2 提到 1 MHz 之后，这里就可以改成 6，帧率还能再翻一截。
 *
 * 代价：刷新率越高积分时间越短、噪声越大（32 Hz 约为 16 Hz 的 1.4 倍）。 */
#define SENSOR_REFRESH_RATE 5

/* 整帧合理性门限：偶发的一整帧坏数据（I2C 位翻转、从机瞬时抖动）会让全屏温度和
 * MAX/MIN 一起跑飞。用"整帧平均温度相对上一帧的跳变"判定，超过就丢弃这一帧，
 * 屏幕上继续显示上一帧，下一帧自然恢复。热像仪的真实场景平均温度不会在 125 ms
 * 内跳变十几度，所以这个门限不会误杀正常画面。 */
#define FRAME_MEAN_JUMP_C   15.0f

/* ---------------- 界面布局（像素） ----------------
 * 320x240 屏：顶部状态栏 y=0..19，图像 y=20..223（272x204），底部状态栏 y=224..239，
 * 右侧 x=272..319 空带放温度色标。注意任何画在 y>=20 的字都会被图像盖住。 */
#define CSCALE_X   280   /* 色标左上角 X */
#define CSCALE_Y   34    /* 色标左上角 Y */
#define CSCALE_W   12    /* 色标宽度 */
#define CSCALE_H   166   /* 色标高度 */

/* 1 = 底部显示 spk/mv 调试信息（调参时用）；0 = 只显示 fps */
#define UI_DEBUG   0


// 色彩方案枚举
typedef enum {
  COLOR_SCHEME_COLD_HOT,  // 冷热色调
  COLOR_SCHEME_IRON,      // 铁红色
  COLOR_SCHEME_GRAYSCALE, // 灰度
  COLOR_SCHEME_MAX
} ColorScheme;

// RGB565颜色分量宏
#define SCALE_R 0x1F  // 5bit最大值
#define SCALE_G 0x3F  // 6bit最大值
#define SCALE_B 0x1F

 // 将归一化后的数据转换为适合rgb565格式的色彩数值
uint16_t Gray16ToRGB565(uint16_t gray, ColorScheme scheme);
FRESULT set_bmp_header(FIL *file, char *FILE_NAME);
FRESULT set_bmp_write_image(FIL *file, uint16_t *image);

// MLX90640相关数据
unsigned short EE[832];
unsigned short Frame[834];
paramsMLX90640 MLXPars;
float Vdd, Ta, Tr;

/* 子页合并状态：bit0 / bit1 分别表示子页 0 / 1 是否已经收到过。
 *
 * MLX90640 的 32x24 阵列被分成两个子页交替测量（chess 模式按 (行+列) 奇偶分，
 * interleaved 模式按行奇偶分）。MLX90640_CalculateTo() 每次只计算"当前子页"的
 * 384 个像素，其余像素保留 result 数组里的旧值 —— 所以只要把同一块 raw_data
 * 跨帧复用，两帧就自动拼成一幅完整图像，这就是本工程的双子页合并方式。
 *
 * 注意：不要改成"先把两帧原始数据合并再算温度"，CalculateTo() 仍然只会更新
 * 一半像素，另一半会变成上一帧的旧值。合并唯一的副作用是启动时另一半还是
 * 上电初值 0 ℃，所以必须等两个子页都到齐再出图（见 coreapp_loop）。 */
static uint8_t subpage_mask = 0;
/* EE（标定参数）读取成功才允许做坏点校正，否则坏点表不可信 */
static uint8_t ee_ok = 0;
/* 传感器是否已成功读到标定参数；0 时主循环不进入采集流程，只做重试 */
static uint8_t sensor_ok = 0;
static uint32_t sensor_retry_tick = 0;

//原始温度数据缓冲区
float raw_data[32 * 24];
float temp[768];
//最大最小温度
float max_temp, min_temp;

//插值后图像缓冲区
uint16_t image_data[272 * 51];
//临时存储的插值结果
float temp_interp;
//临时存储归一化数据
uint16_t temp_norma;

//共用体，用于将色彩数据转换为16位RGB565格式
union color {
  uint16_t raw;
  struct {
    uint16_t b : 5;
    uint16_t g : 6;
    uint16_t r : 5;
  };
}union_color_t;
uint8_t R, G, B;

//双线性插值结构体
arm_bilinear_interp_instance_f32 bilinearInterp;

//
static uint8_t save_request = 0;   /* 按了保存键，等这一帧渲染完再执行 */
FIL bmp_file;
uint8_t color_flag = 0;//色彩方案选择标志位
uint16_t spike_cnt = 0;//本帧被"尖峰抑制"替换掉的像素数（诊断用）
static uint16_t cscale_buf[CSCALE_W * CSCALE_H]; //右侧温度色标缓冲（RGB565，已按大端存放）

/* 插值坐标预计算表：屏幕每一列/行 -> 源像素下标 + 小数权重。
 * 每帧要算 5.5 万个像素，如果每个都现算坐标再调库函数，-O0 下光插值就要 150 ms，
 * 所以把与图像内容无关的部分（坐标映射、调色板）预先算好。 */
static uint8_t x_idx[IMAGE_WIDTH];   //源列下标 0..RAW_WIDTH-2
static float   x_frac[IMAGE_WIDTH];  //列方向小数权重 0..1
static uint8_t y_idx[IMAGE_HEIGHT];  //源行下标 0..RAW_HEIGHT-2
static float   y_frac[IMAGE_HEIGHT]; //行方向小数权重 0..1

static uint16_t palette_lut[256];    //调色板查找表（256 级），配色切换时重建
static uint8_t  palette_scheme = 0xFF;

/* 帧合理性检查用：上一帧的平均温度 */
static float   prev_mean_temp = 0.0f;
static uint8_t mean_valid     = 0;

/* 上一帧（temp[] 里那一帧）的统计量：渲染发生在下一轮循环，必须跟着一起存 */
static float   snap_max = 0.0f;
static float   snap_min = 0.0f;
static float   snap_ctr = 0.0f;      /* 屏幕中心点温度 */
static uint8_t frame_ready = 0;      /* 是否已有可渲染的完整帧 */
/* 分阶段耗时（ms，诊断用） */
static uint16_t t_read_ms, t_proc_ms, t_draw_ms;

/* 运动自适应显示 */
static float snap_buf[768];   //用单个子页重建出的完整图像（运动时显示）
static float prev_buf[768];   //上一帧温度，用来估计运动强度
static uint8_t snap_mode = 0; //1 = 当前显示单子页重建图
static uint8_t prev_valid = 0;//prev_buf 是否已填充
static float motion_c = 0.0f; //本帧运动强度（变化像素占比 %，诊断用）
static uint32_t fps_tick = 0; //fps 统计：上一次清零的时刻
static uint16_t fps_count = 0;//fps 统计：这一秒内的显示帧数
static uint16_t fps_value = 0;//fps 统计：最近一秒的显示帧率

extern struct time now;

char str[50];

/**
 * @brief  I2C2 总线恢复：从机把 SDA 钳死时，用 9 个 SCL 脉冲把它"敲"出来
 *
 * 触发场景：MCU 在 I2C 传输中途被复位 / 被调试器 halt / 刚烧完程序，
 * 从机（MLX90640）可能一直把 SDA 拉低，之后所有传输都失败 ——
 * 表现为读不到 EE、屏幕一直 "MLX90640 NO RESP"，而且复位也救不回来。
 * 做法：SCL 临时切成 GPIO 推挽打 9 个时钟 + 一个 STOP，再重新初始化 I2C2。
 */
static void i2c2_bus_recover(void)
{
  GPIO_InitTypeDef gpio = {0};

  HAL_I2C_DeInit(&hi2c2);

  /* PB10 = SCL，PB11 = SDA（与 MX_I2C2_Init 里的引脚一致） */
  gpio.Pin   = GPIO_PIN_10 | GPIO_PIN_11;
  gpio.Mode  = GPIO_MODE_OUTPUT_OD;
  gpio.Pull  = GPIO_PULLUP;
  gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  HAL_GPIO_Init(GPIOB, &gpio);

  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_11, GPIO_PIN_SET);   /* 先释放 SDA */

  for (uint8_t i = 0; i < 9U; i++)
  {
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_10, GPIO_PIN_RESET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_10, GPIO_PIN_SET);
    HAL_Delay(1);
  }

  /* 手工补一个 STOP：SCL 高电平期间 SDA 由低变高 */
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_10, GPIO_PIN_RESET);
  HAL_Delay(1);
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_11, GPIO_PIN_RESET);
  HAL_Delay(1);
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_10, GPIO_PIN_SET);
  HAL_Delay(1);
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_11, GPIO_PIN_SET);
  HAL_Delay(1);

  MX_I2C2_Init();   /* 恢复 I2C 外设（AF_OD + 400 kHz） */
}

/**
 * @brief  扫描 I2C2 总线，返回有应答的设备个数
 * @note   只用于开机失败时的诊断：0 个说明总线/供电有问题，而不是读参数失败。
 *         正常情况至少应有 1 个（MLX90640 地址 0x33）。
 */
static uint8_t i2c2_scan(void)
{
  uint8_t found = 0;

  /* 之前的读操作可能把句柄留在 BUSY/错误态，那样扫描会全部返回 BUSY，
   * 得到"0 个设备"的错误结论。先确保外设处于 READY。 */
  if (hi2c2.State != HAL_I2C_STATE_READY)
  {
    HAL_I2C_DeInit(&hi2c2);
    MX_I2C2_Init();
  }

  for (uint8_t addr = 0x08U; addr < 0x78U; addr++)
  {
    if (HAL_I2C_IsDeviceReady(&hi2c2, (uint16_t)(addr << 1), 1U, 2U) == HAL_OK)
    {
      found++;
    }
  }
  return found;
}

/**
 * @brief  读一次 EE 并检查是否读到有效数据
 * @retval 1 = 有效
 */
static uint8_t ee_read_valid(void)
{
  uint16_t i;
  uint16_t valid = 0;

  if (MLX90640_DumpEE(0x33, EE) != 0)
  {
    return 0;
  }

  /* 有效标定数据里绝大多数都是正常数值；整块 0x0000/0xFFFF 说明根本没读回来 */
  for (i = 0; i < 832U; i++)
  {
    if ((EE[i] != 0x0000U) && (EE[i] != 0xFFFFU))
    {
      valid++;
    }
  }

  return (valid >= 100U) ? 1U : 0U;
}

/**
 * @brief  读 MLX90640 的 EEPROM 并解析标定参数
 * @retval 1 = 成功；0 = 失败（I2C 没读到有效数据）
 *
 * 注意：MLX90640_ExtractParameters() 内部有两处 "while(temp < 64)" 的比例计算，
 * 只要 EE 读失败（缓冲区保持上电初值 0），temp 就是 0，那个循环永远出不来 ——
 * 启动会直接卡死在这里。所以调用它之前必须先确认 EE 真的读到了有效数据。
 */
static uint8_t sensor_params_load(void)
{
  uint8_t ok = 0;

  /* 传感器上电/复位后需要一点时间，失败时重试几次 */
  for (uint8_t retry = 0; (retry < 5U) && (!ok); retry++)
  {
    ok = ee_read_valid();
    if (!ok)
    {
      HAL_Delay(200);
    }
  }

  /* 还读不到：很可能是 MCU 在 I2C 传输中途被复位，从机把 SDA 钳死了。
   * 先把总线救出来再试一轮。 */
  if (!ok)
  {
    i2c2_bus_recover();
    for (uint8_t retry = 0; (retry < 3U) && (!ok); retry++)
    {
      ok = ee_read_valid();
      if (!ok)
      {
        HAL_Delay(100);
      }
    }
  }

  if (!ok)
  {
    return 0;
  }

  /* 坏点表先整表填成 0xFFFF（即"无坏点"）：MLX90640_BadPixelsCorrection() 用
   * 0xFFFF 作结束标记，万一参数解析失败，也不会把像素 0 当成坏点。 */
  memset(MLXPars.brokenPixels, 0xFF, sizeof(MLXPars.brokenPixels));
  memset(MLXPars.outlierPixels, 0xFF, sizeof(MLXPars.outlierPixels));
  (void)MLX90640_ExtractParameters(EE, &MLXPars);

  /* 恰好 5 个坏点时 API 不会写结束符，这里强制保留最后一个槽位作结束符
   * （代价是最多校正 4 个点），否则校正函数里的 while 会越界读。 */
  MLXPars.brokenPixels[4] = 0xFFFF;
  MLXPars.outlierPixels[4] = 0xFFFF;

  ee_ok = 1U;
  return 1U;
}

/* ================= 开机画面 =================
 * 320x240 布局：
 *   y=36   THERMAL CAMERA        16x26 青色标题（14 字符 x16 = 224 px 居中）
 *   y=66   副标题                7x10 灰
 *   y=112  进度条 200x10（外框 + 填充）
 *   y=136  当前步骤              7x10 白
 *   y=186  分隔线
 *   y=196  硬件信息              7x10 灰
 * 注意：字库只覆盖 ASCII 32~126，这里所有文字都必须是 ASCII。 */
#define SPLASH_BAR_X   60
#define SPLASH_BAR_Y   112
#define SPLASH_BAR_W   200
#define SPLASH_BAR_H   10
#define SPLASH_TICK_MS 9      /* 进度条每 1% 停留的毫秒数，越大越慢 */

static uint8_t splash_inited = 0;
static uint8_t splash_pct    = 0;   /* 进度条当前值 */

/** 居中写一行文字（按字体宽度算起点，超出左边界时贴边） */
static void splash_text(uint16_t y, const char *s, FontDef font, uint16_t color)
{
  int32_t w = (int32_t)strlen(s) * (int32_t)font.width;
  int32_t x = (320 - w) / 2;

  if (x < 0)
  {
    x = 0;
  }
  ST7789_WriteString((uint16_t)x, y, s, font, color, BLACK);
}

/**
 * @brief 画开机画面的静态部分（标题 / 副标题 / 进度条外框 / 硬件信息）
 * @note  main() 和 coreapp_init() 都会调用，用 splash_inited 保证只清一次屏。
 */
void splash_begin(void)
{
  if (splash_inited)
  {
    return;
  }
  splash_inited = 1;
  splash_pct    = 0;

  ST7789_Fill_Color(BLACK);

  splash_text(36, "THERMAL CAMERA", Font_16x26, CYAN);
  splash_text(66, "32x24 IR ARRAY  -  MLX90640", Font_7x10, GRAY);

  ST7789_DrawRectangle(SPLASH_BAR_X, SPLASH_BAR_Y,
                       (uint16_t)(SPLASH_BAR_X + SPLASH_BAR_W - 1U),
                       (uint16_t)(SPLASH_BAR_Y + SPLASH_BAR_H - 1U), GRAY);
  ST7789_Fill(SPLASH_BAR_X + 2, SPLASH_BAR_Y + 2,
              (uint16_t)(SPLASH_BAR_X + SPLASH_BAR_W - 3U),
              (uint16_t)(SPLASH_BAR_Y + SPLASH_BAR_H - 3U), BLACK);

  ST7789_Fill(SPLASH_BAR_X, 186,
              (uint16_t)(SPLASH_BAR_X + SPLASH_BAR_W - 1U), 186, GRAYBLUE);
  splash_text(196, "STM32F407VET6   DS3231   W25Q64", Font_7x10, GRAY);

  /* 画面已经画好，这时才打开背光：之前面板上的任何内容都不会被看到 */
  HAL_GPIO_WritePin(ST7789_BLK_GPIO_Port, ST7789_BLK_Pin, GPIO_PIN_SET);
}

/**
 * @brief 进度条动画推进到 pct
 * @note  每 1% 只补画新增的那一小段，然后停 SPLASH_TICK_MS 毫秒，
 *        这样进度条是"一格一格"走上去的，而不是瞬间跳到位。
 *        总时长约 100 x SPLASH_TICK_MS。
 */
static void splash_bar_animate(uint8_t pct)
{
  const uint16_t ix = SPLASH_BAR_X + 2;
  const uint16_t iy = SPLASH_BAR_Y + 2;
  const uint16_t iw = SPLASH_BAR_W - 4;
  const uint16_t ih = SPLASH_BAR_H - 4;

  if (pct > 100U)
  {
    pct = 100U;
  }

  while (splash_pct < pct)
  {
    uint16_t x0 = (uint16_t)(ix + (uint32_t)iw * splash_pct / 100U);
    uint16_t x1 = (uint16_t)(ix + (uint32_t)iw * (splash_pct + 1U) / 100U - 1U);

    splash_pct++;
    if (x1 >= x0)
    {
      ST7789_Fill(x0, iy, x1, (uint16_t)(iy + ih - 1U), CYAN);
    }
    HAL_Delay(SPLASH_TICK_MS);
  }
}

/** 推进一步：先换状态文字，再让进度条平滑走到目标值 */
void splash_step(uint8_t pct, const char *msg)
{
  ST7789_Fill(0, 134, 319, 150, BLACK);
  splash_text(136, msg, Font_7x10, WHITE);
  splash_bar_animate(pct);
}

/** 初始化失败：进度条整条变红，显示原因并停留 1.5 s */
static void splash_fail(uint8_t i2c_devices)
{
  splash_pct = 100;
  ST7789_Fill(SPLASH_BAR_X + 2, SPLASH_BAR_Y + 2,
              (uint16_t)(SPLASH_BAR_X + SPLASH_BAR_W - 3U),
              (uint16_t)(SPLASH_BAR_Y + SPLASH_BAR_H - 3U), RED);

  ST7789_Fill(0, 132, 319, 168, BLACK);
  splash_text(134, "MLX90640 NO RESP", Font_11x18, RED);

  /* 0 个应答 = 总线/供电/接线问题；>=1 说明总线上有设备，但读参数失败 */
  sprintf(str, "I2C DEVICES FOUND: %u", (unsigned)i2c_devices);
  splash_text(160, str, Font_7x10, GRAY);

  HAL_Delay(1500);
  ST7789_Fill_Color(BLACK);
}

void coreapp_init(void)
{
  splash_begin();

  /* ---- 1) 传感器 ---- */
  splash_step(40, "INITIALIZING SENSOR...");
  MLX90640_SetRefreshRate(0x33, SENSOR_REFRESH_RATE);   /* 见 SENSOR_REFRESH_RATE 注释 */

  splash_step(55, "READING SENSOR EEPROM...");
  sensor_ok = sensor_params_load();
  if (!sensor_ok)
  {
    splash_fail(i2c2_scan());
    return;
  }

  /* ---- 2) 插值准备 ---- */
  splash_step(75, "PREPARING INTERPOLATION...");
  bilinearInterp.numCols = 32;
  bilinearInterp.numRows = 24;
  bilinearInterp.pData   = temp;

  /* 预计算插值坐标（含边界夹紧，避免落到最后一个采样点导致越界读） */
  for (uint16_t w = 0; w < IMAGE_WIDTH; w++)
  {
    float fx = (float)(w / 8.741935f);
    uint8_t xi;

    if (fx > INTERP_XMAX)
    {
      fx = INTERP_XMAX;
    }
    xi = (uint8_t)fx;
    x_idx[w]  = xi;
    x_frac[w] = fx - (float)xi;
  }
  for (uint16_t h = 0; h < IMAGE_HEIGHT; h++)
  {
    float fy = (float)(h / 8.826086);
    uint8_t yi;

    if (fy > INTERP_YMAX)
    {
      fy = INTERP_YMAX;
    }
    yi = (uint8_t)fy;
    y_idx[h]  = yi;
    y_frac[h] = fy - (float)yi;
  }

  /* ---- 3) 就绪 ---- */
  splash_step(100, "READY - ACQUIRING...");
  HAL_Delay(250);

  ST7789_Fill_Color(BLACK);
}


/**
 * @brief  抑制孤立的单像素温度尖峰
 * @param  d     温度数组（768 点，行优先，24 行 x 32 列）
 * @param  limit 判定阈值（℃）
 * @retval 本帧被替换掉的像素数
 *
 * 判据：某点比它"所有存在的四邻域"都高出（或都低于）limit 以上，才算孤立尖峰。
 * 只要求比邻居众数突出、而不是比中值突出，目的是保住热目标的边缘——
 * 热目标边缘上的点至少有一个同样热的邻居，不会被判定为孤立点。
 * 替换值取四邻域的中值，避免把噪声平均进来。
 */
static uint16_t suppress_spikes(float *d, float limit)
{
  uint16_t replaced = 0;

  for (uint8_t h = 0; h < 24; h++)
  {
    for (uint8_t w = 0; w < 32; w++)
    {
      uint16_t i = (uint16_t)(h * 32 + w);
      float nb[4];
      uint8_t k = 0;
      float hi, lo, mid;

      /* 收集存在的正交邻居：角落 2 个、边上 3 个、内部 4 个 */
      if (w > 0)  nb[k++] = d[i - 1];
      if (w < 31) nb[k++] = d[i + 1];
      if (h > 0)  nb[k++] = d[i - 32];
      if (h < 23) nb[k++] = d[i + 32];

      hi = lo = nb[0];
      for (uint8_t j = 1; j < k; j++)
      {
        if (nb[j] > hi) hi = nb[j];
        if (nb[j] < lo) lo = nb[j];
      }

      if ((d[i] > hi + limit) || (d[i] < lo - limit))
      {
        /* 插入排序后取中值，k = 2 / 3 / 4 都适用 */
        for (uint8_t a = 1; a < k; a++)
        {
          float v = nb[a];
          uint8_t b = a;
          while ((b > 0) && (nb[b - 1] > v))
          {
            nb[b] = nb[b - 1];
            b--;
          }
          nb[b] = v;
        }
        mid = (k & 1U) ? nb[k >> 1] : ((nb[(k >> 1) - 1] + nb[k >> 1]) * 0.5f);

        d[i] = mid;
        replaced++;
      }
    }
  }

  return replaced;
}

/* 该像素属于哪个子页：chess 模式按 (行+列) 奇偶，interleaved 模式按行奇偶。
 * 与 MLX90640_CalculateTo() 内部的 ilPattern / chessPattern 完全一致。 */
static uint8_t pixel_pattern(uint8_t r, uint8_t c, uint8_t chess)
{
  return chess ? (uint8_t)((r + c) & 1U) : (uint8_t)(r & 1U);
}

/**
 * @brief  用当前子页重建一幅"时间一致"的完整图像
 * @param  src     两子页合并后的温度数组
 * @param  dst     输出（768 点）
 * @param  subpage 本帧的子页号（0/1）
 * @param  chess   1 = chess 模式，0 = interleaved 模式
 *
 * 当前子页的 384 个像素是本帧新测的，直接搬过来；缺失的另一半用"同子页的邻居"
 * 插值补全：chess 模式取 4 个对角邻居，interleaved 模式取上下邻居。
 * 这样整幅图像都来自同一个测量时刻，相机移动时不会再出现两个时刻拼在一起
 * 的棋盘/条带；代价是细节比两子页合并图软一些。
 */
static void build_snapshot(const float *src, float *dst, uint8_t subpage, uint8_t chess)
{
  for (uint8_t r = 0; r < 24; r++)
  {
    for (uint8_t c = 0; c < 32; c++)
    {
      uint16_t i = (uint16_t)(r * 32 + c);

      if (pixel_pattern(r, c, chess) == subpage)
      {
        dst[i] = src[i];
        continue;
      }

      float sum = 0.0f;
      uint8_t n = 0;

      if (chess)
      {
        if ((r > 0)  && (c > 0))  { sum += src[i - 33]; n++; }
        if ((r > 0)  && (c < 31)) { sum += src[i - 31]; n++; }
        if ((r < 23) && (c > 0))  { sum += src[i + 31]; n++; }
        if ((r < 23) && (c < 31)) { sum += src[i + 33]; n++; }
      }
      else
      {
        if (r > 0)  { sum += src[i - 32]; n++; }
        if (r < 23) { sum += src[i + 32]; n++; }
      }

      dst[i] = (n > 0) ? (sum / (float)n) : src[i];
    }
  }
}

#if MOTION_ADAPTIVE
/**
 * @brief  估计运动强度
 * @param  cur   本幅完整图像的温度
 * @param  prev  上一幅完整图像的温度
 * @retval "变化超过 MOTION_PIX_C"的像素占比（%）
 * @note   两个子页都已读完，768 个像素相对上一幅图都是新的，直接全图统计。
 */
static float estimate_motion(const float *cur, const float *prev)
{
  uint16_t changed = 0;

  for (uint16_t i = 0; i < 768; i++)
  {
    float d = cur[i] - prev[i];
    if (d < 0.0f) d = -d;

    if (d > MOTION_PIX_C)
    {
      changed++;
    }
  }

  return ((float)changed * 100.0f / 768.0f);
}
#endif  /* MOTION_ADAPTIVE */

/**
 * @brief  读一个子页，并把它的 384 个像素算进 raw_data
 * @retval 子页号（0 或 1）
 *
 * 一次 GetFrameData 只有当前子页的 384 个像素是新的；CalculateTo 也只更新这一半，
 * 另一半保留 raw_data 里的旧值。所以连读两次（两个子页）才凑成一幅完整图像。
 */
static uint8_t read_subpage(void)
{
  int8_t status;
  uint8_t fails = 0;

  // 获取数据（-8 / 负数是 I2C 错误，重试）
  while (((status = MLX90640_GetFrameData(0x33, Frame)) != 0) && (status != 1))
  {
    ST7789_WriteString(0, 0, "GetFrameData Failed", Font_11x18, WHITE, BLACK);
    HAL_Delay(1000);

    /* 连续失败 3 次就认为总线被从机钳死，做一次总线恢复再继续，
     * 避免一直卡在 "GetFrameData Failed" 里。 */
    if (++fails >= 3U)
    {
      fails = 0;
      i2c2_bus_recover();
    }
  }

  Vdd = MLX90640_GetVdd(Frame, &MLXPars); //计算 Vdd（这句可有可无）
  Ta = MLX90640_GetTa(Frame, &MLXPars);   //计算实时外壳温度
  Tr = Ta - 8.0;                          //环境温度用于温度补偿（手册：壳温 - 8℃）
  MLX90640_CalculateTo(Frame, &MLXPars, 0.95, Tr, raw_data); //只更新当前子页的像素

  return (uint8_t)(status & 0x01);
}

/**
 * @brief  重建调色板查找表（配色方案变化时才做，256 次）
 * @note   内层循环每帧调用 5.5 万次 Gray16ToRGB565()，改成查表后
 *         每次只剩一次数组访问。
 */
static void palette_rebuild(uint8_t scheme)
{
  if (palette_scheme == scheme)
  {
    return;
  }
  for (uint16_t i = 0; i < 256U; i++)
  {
    palette_lut[i] = Gray16ToRGB565((uint16_t)(i * 257U), (ColorScheme)scheme);
  }
  palette_scheme = scheme;
}

/**
 * @brief  把上一帧已经算好的温度渲染到屏幕（状态栏 + 色标 + 伪彩图像 + 准星）
 * @note   调用时机：读完子页 A 之后、等子页 B 之前。
 *         16 Hz 下传感器每 62.5 ms 才出一个子页，这期间 CPU 本来在空转等 I2C；
 *         把渲染放进这个空档，绘制时间就被传感器的出图节奏完全吸收了，
 *         帧周期从 ~148 ms 降到传感器上限的 ~125 ms（8 fps）。
 *         代价是屏幕比传感器晚一帧（约 0.12 s），热像仪上完全无感。
 *         用到的 snap_max / snap_min / snap_ctr 都是与 temp[] 同一帧的统计量。
 */
static void render_frame(void)
{
  fps_count++;   /* 只有真正渲染了一帧才计数 */

  /* ---- 顶部状态栏：时间 / 中心点温度 / MAX / MIN ----
   * MAX、MIN 两行必须完整落在 y=0..19：图像从 y=20 开始，超出 1 行就会被盖住。
   * 7x10 字体放在 y=0 与 y=10 正好占 0..9 和 10..19。 */
  sprintf(str, "%02d:%02d:%02d", now.hour, now.min, now.sec);
  ST7789_WriteString(4, 1, str, Font_11x18, WHITE, BLACK);

  /* 中心点温度：屏幕 (136,102) 对应温度阵列 (行11.5, 列15.5)，
   * 翻转后温度行 11 来自 raw_data 行 23-11=12，列取 16。 */
  /* 先擦后写：这些温度是右对齐/定宽显示的，数值位数一变起点就移动，
   * 不擦的话 100.0 变回 35.0 时最左边那个 '1' 会一直留在屏上。 */
  ST7789_Fill(104, 1, 186, 18, BLACK);
  sprintf(str, "C %4.1f", snap_ctr);
  ST7789_WriteString(104, 1, str, Font_11x18, YELLOW, BLACK);

  ST7789_Fill(240, 0, 319, 9, BLACK);
  sprintf(str, "MAX %4.1f", snap_max);
  ST7789_WriteString((uint16_t)(316 - (int)strlen(str) * 7), 0,
                     str, Font_7x10, BRRED, BLACK);

  ST7789_Fill(240, 10, 319, 19, BLACK);
  sprintf(str, "MIN %4.1f", snap_min);
  ST7789_WriteString((uint16_t)(316 - (int)strlen(str) * 7), 10,
                     str, Font_7x10, GBLUE, BLACK);

  /* ---- 右侧竖向温度色标：跟随当前配色方案，上高下低 ---- */
  for (uint16_t i = 0; i < CSCALE_H; i++)
  {
    uint16_t gray = (uint16_t)(65535U - (uint32_t)i * 65535U / (CSCALE_H - 1U));
    uint16_t c = Gray16ToRGB565(gray, (ColorScheme)color_flag);

    c = (uint16_t)((c << 8) | (c >> 8));           /* ST7789 按高字节在前接收 */
    for (uint8_t k = 0; k < CSCALE_W; k++)
    {
      cscale_buf[i * CSCALE_W + k] = c;
    }
  }
  ST7789_DrawImage(CSCALE_X, CSCALE_Y, CSCALE_W, CSCALE_H, cscale_buf);

  ST7789_Fill(292, 24, 319, 33, BLACK);
  sprintf(str, "%.0f", snap_max);
  ST7789_WriteString((uint16_t)(316 - (int)strlen(str) * 7), 24,
                     str, Font_7x10, BRRED, BLACK);

  ST7789_Fill(292, 202, 319, 211, BLACK);
  sprintf(str, "%.0f", snap_min);
  ST7789_WriteString((uint16_t)(316 - (int)strlen(str) * 7), 202,
                     str, Font_7x10, GBLUE, BLACK);
  ST7789_WriteString(302, 214, "'C", Font_7x10, GRAY, BLACK);

  /* ---- 底部状态栏：日期 / 当前配色 / fps ---- */
  sprintf(str, "%02d-%02d", now.mon, now.day);
  ST7789_WriteString(4, 228, str, Font_7x10, GRAY, BLACK);

  switch (color_flag)
  {
    case COLOR_SCHEME_IRON:
      ST7789_WriteString(64, 228, "IRON", Font_7x10, BRRED, BLACK);
      break;
    case COLOR_SCHEME_GRAYSCALE:
      ST7789_WriteString(64, 228, "GRAY", Font_7x10, WHITE, BLACK);
      break;
    default:
      ST7789_WriteString(64, 228, "COLD", Font_7x10, GBLUE, BLACK);
      break;
  }

  ST7789_Fill(268, 228, 319, 237, BLACK);
  sprintf(str, "%ufps", (unsigned)fps_value);
  ST7789_WriteString((uint16_t)(316 - (int)strlen(str) * 7), 228,
                     str, Font_7x10, GRAY, BLACK);
  //进行插值处理：坐标映射与调色板都已预先算好，内层循环不含函数调用
  palette_rebuild((uint8_t)color_flag);

  {
    float span     = snap_max - snap_min;
    float inv_span = (span > 0.05f) ? (65535.0f / span) : 0.0f;

    for (uint8_t n = 0; n < 4; n++)
    {
      for (uint16_t h = 0; h < 51; h++)
      {
        uint16_t gy  = (uint16_t)(h + n * 51);      /* 0..IMAGE_HEIGHT-1 */
        uint8_t  yi  = y_idx[gy];
        float    yf  = y_frac[gy];
        const float *row0 = &temp[(uint16_t)yi * 32];
        const float *row1 = row0 + 32;
        uint16_t *dst = &image_data[h * 272];

        for (uint16_t w = 0; w < 272; w++)
        {
          uint8_t xi = x_idx[w];
          float   xf = x_frac[w];
          float   top = row0[xi] + (row0[xi + 1] - row0[xi]) * xf;
          float   bot = row1[xi] + (row1[xi + 1] - row1[xi]) * xf;
          float   v   = top + (bot - top) * yf;
          uint16_t norm = (uint16_t)((v - snap_min) * inv_span);
          uint16_t c = palette_lut[norm >> 8];

          dst[w] = (uint16_t)((c << 8) | (c >> 8));   /* ST7789 按高字节在前接收 */
        }
      }

      ST7789_DrawImage(0, n * 51 + 20, 272, 51, image_data);
    }
  }
  /* ---- 中心十字准星：图像中心 (136,122)，画在图像之上 ----
   * 1 px 线在 2 寸屏上太细，改成 3 px 粗 + 1 px 黑描边：
   * 先画黑色外框（比白线四周各宽 1 px），再画白色准星，
   * 这样在亮背景（热目标）和暗背景上都清晰。中心留 8x7 px 空腔不挡读数点。 */
  ST7789_Fill(121, 120, 132, 124, BLACK);   /* 左臂黑边 */
  ST7789_Fill(140, 120, 151, 124, BLACK);   /* 右臂黑边 */
  ST7789_Fill(134, 107, 138, 118, BLACK);   /* 上臂黑边 */
  ST7789_Fill(134, 126, 138, 137, BLACK);   /* 下臂黑边 */

  ST7789_Fill(122, 121, 131, 123, WHITE);   /* 左臂 */
  ST7789_Fill(141, 121, 150, 123, WHITE);   /* 右臂 */
  ST7789_Fill(135, 108, 137, 117, WHITE);   /* 上臂 */
  ST7789_Fill(135, 127, 137, 136, WHITE);   /* 下臂 */
}


/**
 * @brief 把一段（51 行）伪彩图像渲染进 image_data，字节序按 BMP（小端）准备
 * @note  与屏幕渲染用的是同一套坐标表和调色板，只是不做字节交换。
 */
static void render_segment_bmp(const float *src, float tmin, float inv_span, uint8_t seg)
{
  for (uint16_t h = 0; h < 51U; h++)
  {
    uint16_t gy  = (uint16_t)(h + seg * 51U);
    uint8_t  yi  = y_idx[gy];
    float    yf  = y_frac[gy];
    const float *row0 = &src[(uint16_t)yi * 32];
    const float *row1 = row0 + 32;
    uint16_t *dst = &image_data[h * 272];

    for (uint16_t w = 0; w < 272U; w++)
    {
      uint8_t xi = x_idx[w];
      float   xf = x_frac[w];
      float   top = row0[xi] + (row0[xi + 1] - row0[xi]) * xf;
      float   bot = row1[xi] + (row1[xi + 1] - row1[xi]) * xf;
      float   v   = top + (bot - top) * yf;
      uint16_t norm = (uint16_t)((v - tmin) * inv_span);

      dst[w] = palette_lut[norm >> 8];   /* 小端，BMP 直接可用 */
    }
  }
}

/* ---- 保存时的提示框 ----
 * 范围必须完全落在热力图区域内（x=0..271, y=20..223）：
 * 屏幕 x=272..279 是热力图右边缘到色标之间的 8 px 空隙，渲染时从来没人画它，
 * 提示框要是伸进去，那一截边框会一直留在屏上（下一帧覆盖不到）。 */
#define TOAST_X0  20
#define TOAST_Y0  96
#define TOAST_X1  251
#define TOAST_Y1  143
/* 文字必须按"框的中心"对齐，不能按屏幕中心（320/2=160）——
 * 框中心是 135，差 25 px，会明显偏右。 */
#define TOAST_W   (TOAST_X1 - TOAST_X0 + 1)
#define TOAST_CX  (TOAST_X0 + TOAST_W / 2)

/**
 * @brief 屏幕中央弹一个提示框
 * @note  只画一次：下一帧的正常渲染会把整块区域覆盖，不需要手动清除。
 *        两行文字都用位图字体，只能是 ASCII。
 */
static void ui_toast(const char *title, const char *sub, uint16_t color)
{
  uint16_t x;

  ST7789_Fill(TOAST_X0, TOAST_Y0, TOAST_X1, TOAST_Y1, BLACK);
  ST7789_DrawRectangle(TOAST_X0, TOAST_Y0, TOAST_X1, TOAST_Y1, color);

  x = (uint16_t)(TOAST_CX - (int)strlen(title) * 11 / 2);
  ST7789_WriteString(x, TOAST_Y0 + 7, title, Font_11x18, color, BLACK);

  if ((sub != NULL) && (sub[0] != '\0'))
  {
    x = (uint16_t)(TOAST_CX - (int)strlen(sub) * 7 / 2);
    ST7789_WriteString(x, TOAST_Y0 + 30, sub, Font_7x10, GRAY, BLACK);
  }
}

/**
 * @brief 把当前这一帧（temp[] / snap_*）存成 BMP
 * @note  只能在 PC 没挂载这个盘的时候调用：MSC 下主机缓存着 FAT/目录扇区，
 *        设备侧再写同一个文件系统会让两边不一致。
 */
static void save_current_frame(void)
{
  char file_name[16];
  float span = snap_max - snap_min;
  float inv  = (span > 0.05f) ? (65535.0f / span) : 0.0f;
  FRESULT res;

  sprintf(file_name, "%02d%02d%02d.bmp", now.hour, now.min, now.sec);
  ui_toast("SAVING...", file_name, WHITE);

  res = set_bmp_header(&bmp_file, file_name);
  if (res == FR_OK)
  {
    for (uint8_t n = 0; n < 4U; n++)
    {
      render_segment_bmp(temp, snap_min, inv, n);
      res = set_bmp_write_image(&bmp_file, image_data);
      if (res != FR_OK)
      {
        break;
      }
    }
    (void)f_close(&bmp_file);
  }

  if (res == FR_OK)
  {
    ui_toast("SAVED", file_name, GREEN);
  }
  else
  {
    sprintf(file_name, "FRESULT %d", (int)res);
    ui_toast("SAVE FAILED", file_name, RED);
  }
  HAL_Delay(700);
}

/* ================= 按键（1 kHz 扫描，在 SysTick 里调用） =================
 * 硬件两套开关，共 8 个信号，经 10k 串阻接在 PD0~PD7，MCU 内部上拉、按下接地：
 *   摇杆 SW3：左 / 按下 / 右     五向 SW4~SW8：↑ → 中 ↓ ←
 *     PD0 SW2_RG 摇杆右    PD1 SW2_OK 摇杆按下   PD2 SW2_LF 摇杆左
 *     PD3 SW_UP  五向↑     PD4 SW_RG  五向→      PD5 SW_OK  五向中
 *     PD6 SW_DW  五向↓     PD7 SW_LF  五向←
 * 主循环只有 6 fps，直接在循环里判电平会漏掉 100~150 ms 的短按，
 * 所以统一在 SysTick（1 ms）里扫描，主循环只取事件。 */
#define BTN_ROCK_L   0
#define BTN_ROCK_R   1
#define BTN_ROCK_P   2
#define BTN_UP       3
#define BTN_RIGHT    4
#define BTN_CENTER   5
#define BTN_DOWN     6
#define BTN_LEFT     7
#define BTN_COUNT    8

#define BTN_LONG_MS       800U    /* 普通长按 */
#define BTN_VLONG_MS      2000U   /* 超长按：进入校时用，防误触 */
#define BTN_REPEAT_DELAY  600U    /* 按住多久开始连发 */
#define BTN_REPEAT_MS     120U    /* 连发间隔 */

typedef struct
{
  GPIO_TypeDef *port;
  uint16_t      pin;
  uint16_t      hold_ms;
  uint8_t       down;
  uint8_t       long_sent;
  uint8_t       evt_short;
  uint8_t       evt_long;
  uint8_t       evt_vlong;
  uint8_t       evt_repeat;
} btn_t;

static btn_t btns[BTN_COUNT] =
{
  { SW2_LF_GPIO_Port, SW2_LF_Pin, 0, 0, 0, 0, 0, 0, 0 },   /* 摇杆左 */
  { SW2_RG_GPIO_Port, SW2_RG_Pin, 0, 0, 0, 0, 0, 0, 0 },   /* 摇杆右 */
  { SW2_OK_GPIO_Port, SW2_OK_Pin, 0, 0, 0, 0, 0, 0, 0 },   /* 摇杆按下 */
  { SW_UP_GPIO_Port,  SW_UP_Pin,  0, 0, 0, 0, 0, 0, 0 },   /* 五向 ↑ */
  { SW_RG_GPIO_Port,  SW_RG_Pin,  0, 0, 0, 0, 0, 0, 0 },   /* 五向 → */
  { SW_OK_GPIO_Port,  SW_OK_Pin,  0, 0, 0, 0, 0, 0, 0 },   /* 五向 中 */
  { SW_DW_GPIO_Port,  SW_DW_Pin,  0, 0, 0, 0, 0, 0, 0 },   /* 五向 ↓ */
  { SW_LF_GPIO_Port,  SW_LF_Pin,  0, 0, 0, 0, 0, 0, 0 },   /* 五向 ← */
};

/** 1 ms 周期调用（SysTick_Handler） */
void btn_scan_isr(void)
{
  for (uint8_t i = 0; i < BTN_COUNT; i++)
  {
    btn_t  *b   = &btns[i];
    uint8_t now = (HAL_GPIO_ReadPin(b->port, b->pin) == GPIO_PIN_RESET) ? 1U : 0U;

    if (now)
    {
      if (!b->down)
      {
        b->down      = 1;
        b->hold_ms   = 0;
        b->long_sent = 0;
      }
      else if (b->hold_ms < 0xFFF0U)
      {
        b->hold_ms++;

        if (!b->long_sent && (b->hold_ms >= BTN_LONG_MS))
        {
          b->long_sent = 1;
          b->evt_long  = 1;
        }
        else if (b->long_sent)
        {
          if (b->hold_ms >= BTN_VLONG_MS)
          {
            b->evt_vlong = 1;
          }
          if ((b->hold_ms >= BTN_REPEAT_DELAY) &&
              (((b->hold_ms - BTN_REPEAT_DELAY) % BTN_REPEAT_MS) == 0U))
          {
            b->evt_repeat = 1;
          }
        }
      }
    }
    else if (b->down)
    {
      b->down = 0;
      if (!b->long_sent)
      {
        b->evt_short = 1;
      }
    }
  }
}

/* 事件"取走即清零"（ISR 写、主循环读，偶尔丢一个边沿不影响操作） */
static uint8_t btn_short(uint8_t i)  { uint8_t e = btns[i].evt_short;  btns[i].evt_short  = 0; return e; }
static uint8_t btn_vlong(uint8_t i)  { uint8_t e = btns[i].evt_vlong;  btns[i].evt_vlong  = 0; return e; }
static uint8_t btn_repeat(uint8_t i) { uint8_t e = btns[i].evt_repeat; btns[i].evt_repeat = 0; return e; }

/** 清空所有待处理事件（切换模式时用，避免旧事件残留导致误动作） */
static void btn_flush(void)
{
  for (uint8_t i = 0; i < BTN_COUNT; i++)
  {
    btns[i].evt_short  = 0;
    btns[i].evt_long   = 0;
    btns[i].evt_vlong  = 0;
    btns[i].evt_repeat = 0;
  }
}

/* ================= 校时界面 =================
 * 操作：← / → 选字段，↑ / ↓ 改数值（按住连发），中键保存退出，摇杆按下取消。 */
#define SET_FIELDS  6U      /* 年 月 日 时 分 秒 */

static uint8_t  set_mode  = 0;
static uint8_t  set_field = 0;
static uint16_t set_year;
static uint8_t  set_mon, set_day, set_hour, set_min, set_sec;

/** 某年某月有多少天 */
static uint8_t days_in_month(uint16_t year, uint8_t mon)
{
  static const uint8_t d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  uint8_t r = d[(mon - 1U) % 12U];

  if ((mon == 2U) && (year % 4U == 0U) && ((year % 100U != 0U) || (year % 400U == 0U)))
  {
    r = 29;
  }
  return r;
}

/** 画一个字段：选中时黄色 + 下划线 */
static void set_field_draw(uint16_t x, uint16_t y, const char *s, uint8_t active)
{
  ST7789_WriteString(x, y, s, Font_11x18, active ? YELLOW : WHITE, BLACK);

  if (active)
  {
    ST7789_Fill(x, (uint16_t)(y + 20),
                (uint16_t)(x + (uint16_t)strlen(s) * 11U - 1U),
                (uint16_t)(y + 21), YELLOW);
  }
}

/** 重画日期行 + 时间行（只擦这两行，整屏不清，避免闪烁） */
static void set_draw_lines(void)
{
  char     buf[8];
  uint16_t x;

  ST7789_Fill(100, 96, 222, 122, BLACK);
  x = 105;
  sprintf(buf, "%04u", (unsigned)set_year);
  set_field_draw(x, 96, buf, (uint8_t)(set_field == 0U)); x += 4U * 11U;
  set_field_draw(x, 96, "-", 0);                          x += 11U;
  sprintf(buf, "%02u", (unsigned)set_mon);
  set_field_draw(x, 96, buf, (uint8_t)(set_field == 1U)); x += 2U * 11U;
  set_field_draw(x, 96, "-", 0);                          x += 11U;
  sprintf(buf, "%02u", (unsigned)set_day);
  set_field_draw(x, 96, buf, (uint8_t)(set_field == 2U));

  ST7789_Fill(110, 140, 212, 166, BLACK);
  x = 116;
  sprintf(buf, "%02u", (unsigned)set_hour);
  set_field_draw(x, 140, buf, (uint8_t)(set_field == 3U)); x += 2U * 11U;
  set_field_draw(x, 140, ":", 0);                          x += 11U;
  sprintf(buf, "%02u", (unsigned)set_min);
  set_field_draw(x, 140, buf, (uint8_t)(set_field == 4U)); x += 2U * 11U;
  set_field_draw(x, 140, ":", 0);                          x += 11U;
  sprintf(buf, "%02u", (unsigned)set_sec);
  set_field_draw(x, 140, buf, (uint8_t)(set_field == 5U));
}

/** 当前字段 ±1（带上下界回绕） */
static void set_adjust(int8_t delta)
{
  uint16_t lo, hi;

  switch (set_field)
  {
    case 0: lo = 2000U; hi = 2099U; break;
    case 1: lo = 1U;    hi = 12U;   break;
    case 2: lo = 1U;    hi = days_in_month(set_year, set_mon); break;
    case 3: lo = 0U;    hi = 23U;   break;
    default: lo = 0U;   hi = 59U;   break;
  }

  switch (set_field)
  {
    case 0:
      set_year = (delta > 0) ? ((set_year >= hi) ? (uint16_t)lo : (uint16_t)(set_year + 1U))
                             : ((set_year <= lo) ? (uint16_t)hi : (uint16_t)(set_year - 1U));
      break;
    case 1:
      set_mon = (delta > 0) ? ((set_mon >= (uint8_t)hi) ? (uint8_t)lo : (uint8_t)(set_mon + 1U))
                            : ((set_mon <= (uint8_t)lo) ? (uint8_t)hi : (uint8_t)(set_mon - 1U));
      break;
    case 2:
      set_day = (delta > 0) ? ((set_day >= (uint8_t)hi) ? (uint8_t)lo : (uint8_t)(set_day + 1U))
                            : ((set_day <= (uint8_t)lo) ? (uint8_t)hi : (uint8_t)(set_day - 1U));
      break;
    case 3:
      set_hour = (delta > 0) ? ((set_hour >= (uint8_t)hi) ? (uint8_t)lo : (uint8_t)(set_hour + 1U))
                             : ((set_hour <= (uint8_t)lo) ? (uint8_t)hi : (uint8_t)(set_hour - 1U));
      break;
    case 4:
      set_min = (delta > 0) ? ((set_min >= (uint8_t)hi) ? (uint8_t)lo : (uint8_t)(set_min + 1U))
                            : ((set_min <= (uint8_t)lo) ? (uint8_t)hi : (uint8_t)(set_min - 1U));
      break;
    default:
      set_sec = (delta > 0) ? ((set_sec >= (uint8_t)hi) ? (uint8_t)lo : (uint8_t)(set_sec + 1U))
                            : ((set_sec <= (uint8_t)lo) ? (uint8_t)hi : (uint8_t)(set_sec - 1U));
      break;
  }

  /* 改年/月之后日可能越界（3/31 改成 2 月） */
  if (set_day > days_in_month(set_year, set_mon))
  {
    set_day = days_in_month(set_year, set_mon);
  }

  set_draw_lines();
}

/** 写回 DS3231（Writetime 内部会转 BCD） */
static void set_time_write(void)
{
  Writetime(DS3231_YEAR_REG,          (char)(set_year - 2000U));
  Writetime(DS3231_MONTH_CENTURY_REG, (char)set_mon);
  Writetime(DS3231_DATE_REG,          (char)set_day);
  Writetime(DS3231_HOUR_REG,          (char)set_hour);
  Writetime(DS3231_MINUTES_REG,       (char)set_min);
  Writetime(DS3231_SECONDS_REG,       (char)set_sec);

  now.year = (char)(set_year - 2000U);
  now.mon  = (char)set_mon;
  now.day  = (char)set_day;
  now.hour = (char)set_hour;
  now.min  = (char)set_min;
  now.sec  = (char)set_sec;
}

/** 进入校时：用当前 RTC 时间做初值 */
static void set_time_enter(void)
{
  set_year  = (uint16_t)(2000U + (uint16_t)now.year);
  set_mon   = (uint8_t)now.mon;
  set_day   = (uint8_t)now.day;
  set_hour  = (uint8_t)now.hour;
  set_min   = (uint8_t)now.min;
  set_sec   = (uint8_t)now.sec;
  set_field = 0;
  set_mode  = 1;

  btn_flush();      /* 丢掉进入时残留的事件，避免一进来就误动作 */

  ST7789_Fill_Color(BLACK);
  ST7789_WriteString(96, 30, "SET TIME", Font_16x26, CYAN, BLACK);
  /* 提示文字按屏幕中心对齐（320 - 字符数 x 7）/ 2 */
  ST7789_WriteString((uint16_t)((320 - 23 * 7) / 2), 186,
                     "LEFT/RIGHT: SELECT FIELD", Font_7x10, GRAY, BLACK);
  ST7789_WriteString((uint16_t)((320 - 31 * 7) / 2), 200,
                     "UP/DOWN: CHANGE   CENTER: SAVE", Font_7x10, GRAY, BLACK);
  set_draw_lines();
}

/** 校时模式的主循环体：只处理按键 */
static void set_time_handle(void)
{
  /* 选字段 */
  if (btn_short(BTN_LEFT))
  {
    set_field = (set_field == 0U) ? (SET_FIELDS - 1U) : (uint8_t)(set_field - 1U);
    set_draw_lines();
  }
  if (btn_short(BTN_RIGHT))
  {
    set_field = (uint8_t)((set_field + 1U) % SET_FIELDS);
    set_draw_lines();
  }

  /* 改数值（按住连发） */
  if (btn_short(BTN_UP) || btn_repeat(BTN_UP))
  {
    set_adjust(+1);
  }
  if (btn_short(BTN_DOWN) || btn_repeat(BTN_DOWN))
  {
    set_adjust(-1);
  }

  /* 中键：保存并退出 */
  if (btn_short(BTN_CENTER))
  {
    set_time_write();
    set_mode = 0;
    btn_flush();
    ST7789_Fill_Color(BLACK);
    return;
  }

  /* 摇杆按下：取消 */
  if (btn_short(BTN_ROCK_P))
  {
    set_mode = 0;
    btn_flush();
    ST7789_Fill_Color(BLACK);
    return;
  }

  HAL_Delay(20);      /* 校时模式没有采集，加点延时免得空转 */
}

void coreapp_loop(void)
{
  uint8_t sub_a, sub_b, tries = 0;
  uint32_t t_stage = HAL_GetTick();

  /* 传感器没回应（EE 读不到）时不要进主流程：每秒重试一次，
   * 屏上保持提示。以前这种情况会卡死在参数解析的死循环里。 */
  if (!sensor_ok)
  {
    if ((uint32_t)(HAL_GetTick() - sensor_retry_tick) >= 1000U)
    {
      sensor_retry_tick = HAL_GetTick();
      sensor_ok = sensor_params_load();
      if (sensor_ok)
      {
        subpage_mask = 0;
        prev_valid = 0;
        ST7789_Fill_Color(BLACK);
        ST7789_WriteString(0, 0, "MLX90640 OK", Font_11x18, WHITE, BLACK);
      }
      else
      {
        ST7789_WriteString(0, 0, "MLX90640 NO RESP", Font_11x18, RED, BLACK);
      }
    }
    else
    {
      HAL_Delay(20);
    }
    return;
  }

  /* ---- 校时模式：暂停采集与渲染，只处理按键 ---- */
  if (set_mode)
  {
    set_time_handle();
    return;
  }

  /* ---- 1) 连读两个子页，凑成一幅完整图像后再做插值和显示 ----
   * 每次读取只有当前子页的 384 个像素是新的；如果每个子页都刷一次屏，
   * 画面就永远是"一半新时刻 + 一半旧时刻"，相机一移动就被撕成棋盘。
   * 这里把相邻两次读取都读完，raw_data 才是完整的一幅图。 */


  sub_a = read_subpage();
  subpage_mask |= (uint8_t)(1U << sub_a);
  t_read_ms = (uint16_t)(HAL_GetTick() - t_stage);   /* 等 A + 读 A */

  get_time();

  //摇杆左右：切换配色
  if (btn_short(BTN_ROCK_L))
  {
    color_flag++;
    if (color_flag >= COLOR_SCHEME_MAX) color_flag = 0;
  }
  if (btn_short(BTN_ROCK_R))
  {
    color_flag--;
    if (color_flag >= COLOR_SCHEME_MAX) color_flag = 2;
  }

  //五向中键：保存（只记请求，帧末执行）
  if (btn_short(BTN_CENTER))
  {
    if (frame_ready)
    {
      save_request = 1;
    }
  }

  /* 摇杆按下：长按 2 秒才进入校时 —— 短按什么都不做，避免误触把时间改了 */
  if (btn_vlong(BTN_ROCK_P))
  {
    set_time_enter();
    return;
  }

  /* ---- 读子页 B（若和处理撞车读回了同一个子页，就再读一次） ---- */
  {
    uint32_t t_b = HAL_GetTick();

    do
    {
      /* 正常情况下第二次读到的就是另一个子页；若因为处理太慢漏掉了一个子页，
       * 读回来还是同一个，就再读一次，避免拿两个同子页去"合并"。 */
      sub_b = read_subpage();
    } while ((sub_b == sub_a) && (++tries < 3U));

    t_read_ms += (uint16_t)(HAL_GetTick() - t_b);   /* 等 B + 读 B */
  }
  subpage_mask |= (uint8_t)(1U << sub_b);
  t_stage = HAL_GetTick();   /* 处理阶段从这里开始计时 */

  /* fps 统计（约每秒更新一次），用来观察实际显示帧率是否跟得上刷新率 */
  if ((uint32_t)(HAL_GetTick() - fps_tick) >= 1000U)
  {
    fps_value = fps_count;
    fps_count = 0;
    fps_tick = HAL_GetTick();
  }

  /* 两个子页都到齐之前，raw_data 里还有一半是上电初值 0 ℃：
   * 既不能出图（会得到半屏纯黑和错误的 min/max），也不能做坏点校正。 */
  if (subpage_mask != 0x03U)
  {
    ST7789_WriteString(0, 100, "Merge subpages...", Font_11x18, WHITE, BLACK);
    return;
  }

  /* 坏点 / 离群点校正：用相邻有效像素的插值替换坏点。
   * 必须放在子页合并之后，否则会把上一子页的旧值当成邻居。
   * mode：1 = chess（同一子页的邻居在对角线上），0 = interleaved（邻居在同一行）。 */
  if (ee_ok)
  {
    uint8_t badpix_mode = (Frame[832] & 0x1000U) ? 1U : 0U;
    MLX90640_BadPixelsCorrection(MLXPars.brokenPixels, raw_data, (int)badpix_mode, &MLXPars);
    MLX90640_BadPixelsCorrection(MLXPars.outlierPixels, raw_data, (int)badpix_mode, &MLXPars);
  }

  /* 抑制孤立单像素尖峰：必须在算 max/min 之前做，
   * 否则一个尖峰就会把整幅伪彩的色阶拉偏（画面整体变暗、只剩一个亮点）。 */
  spike_cnt = suppress_spikes(raw_data, SPIKE_LIMIT_C);

  /* ---- 帧合理性检查：整帧跑飞就丢弃，屏幕保持上一帧 ----
   * 必须放在运动估计之前：否则坏帧会先把 prev_buf 污染掉，
   * 下一帧的运动强度就是拿坏数据当基准算的，可能误判成静止或剧烈运动。 */
  {
    float mean = 0.0f;
    float jump;

    for (uint16_t i = 0; i < 768; i++)
    {
      mean += raw_data[i];
    }
    mean /= 768.0f;

    jump = (mean > prev_mean_temp) ? (mean - prev_mean_temp) : (prev_mean_temp - mean);
    if (mean_valid && (jump > FRAME_MEAN_JUMP_C))
    {
      return;   /* 这一帧不可信：不更新 temp[]/snap_*，屏幕上保留上一帧 */
    }
    prev_mean_temp = mean;
    mean_valid     = 1;
  }

  /* ---- 运动自适应：这一帧显示"合并图"还是"单子页重建图" ----
   * 合并图分辨率最高，但两半仍相隔一个子页周期（16 Hz 下约 62.5 ms），
   * 相机移动较快时还是会被撕成棋盘；重建图只用最新那个子页，整幅图来自同一时刻。 */
  const float *disp = raw_data;
  {
    uint8_t chess = (Frame[832] & 0x1000U) ? 1U : 0U;

#if MOTION_ADAPTIVE
    motion_c = prev_valid ? estimate_motion(raw_data, prev_buf) : 0.0f;
    if (motion_c > MOTION_HI_PCT)      snap_mode = 1;
    else if (motion_c < MOTION_LO_PCT) snap_mode = 0;
#else
    snap_mode = 1;
#endif

    if (snap_mode)
    {
      /* 用最新读到的子页（sub_b）重建，整幅图来自同一时刻 */
      build_snapshot(raw_data, snap_buf, sub_b, chess);
      disp = snap_buf;
    }

    memcpy(prev_buf, raw_data, sizeof(prev_buf));
    prev_valid = 1;
  }

  //计算温度最大最小值
  /* 注意：这里必须用两个独立的 if。写成 else if 的话，第一个像素若恰好是最小值，
   * 它会走 max 分支而永远不会参与 min 比较，min_temp 会停留在初值 300，
   * 归一化分母变成负数，整幅图像的伪彩都会错乱。 */
  max_temp = -40, min_temp = 300;
  for (uint16_t i = 0; i < 768; i++)
  {
    if (disp[i] > max_temp)max_temp = disp[i];
    if (disp[i] < min_temp)min_temp = disp[i];
  }

  /* ---- 温度垂直翻转进 temp[]，并记下这一帧的统计量，留给下一轮渲染 ---- */
  for (uint8_t h = 0; h < 24; h++)
  {
    for (uint8_t w = 0; w < 32; w++)
    {
      temp[(23-h)*32+w] = disp[h*32+w];
    }
  }
  // for (uint8_t h = 0; h < 24; h++)
  // {
  //   for (uint8_t w = 0; w < 32; w++)
  //   {
  //     raw_data[h*32+w] = temp[h*32+w];
  //   }
  // }
  snap_max = max_temp;
  snap_min = min_temp;
  snap_ctr = temp[11 * 32 + 16];   /* 屏幕中心 (136,102) 对应的温度 */
  frame_ready = 1;

  t_proc_ms = (uint16_t)(HAL_GetTick() - t_stage);   /* 校正 + 统计 + 翻转 */

  /* ---- 渲染这一帧 ----
   * 曾经试过把它挪到"读完 A、等 B"的空档里（想把渲染时间藏掉），
   * 但实测渲染 > 25.5 ms 的空档宽度，反而更容易错过子页，帧率从 5 掉到 4，
   * 所以放回这里：先读完两个子页、算完统计，再一次性画出去。 */
  if (frame_ready)
  {
    uint32_t t_draw0 = HAL_GetTick();
    render_frame();
    t_draw_ms = (uint16_t)(HAL_GetTick() - t_draw0);
  }

#if UI_DEBUG
  /* 诊断：R=读子页 P=处理 D=渲染 各占多少毫秒（量产请把 UI_DEBUG 置 0） */
  sprintf(str, "R%u P%u D%u", (unsigned)t_read_ms, (unsigned)t_proc_ms, (unsigned)t_draw_ms);
  ST7789_WriteString(150, 228, str, Font_7x10, GRAY, BLACK);
#endif

  /* ---- 保存请求：放在渲染之后处理，提示框才看得见 ---- */
  if (save_request)
  {
    save_request = 0;

    if (STORAGE_IsUSBConfigured())
    {
      /* U 盘模式下不往 Flash 写：PC 的驱动缓存里存着 FAT/目录扇区，
       * 设备侧再写同一个文件系统，主机的缓存就过期了。 */
      ui_toast("USB MODE", "SAVE DISABLED", YELLOW);
      HAL_Delay(900);
    }
    else
    {
      save_current_frame();
    }
  }
}





// 主转换函数（纯整数运算）
uint16_t Gray16ToRGB565(uint16_t gray, ColorScheme scheme) {
    uint8_t r = 0, g = 0, b = 0;

    switch(scheme) {
        // ======== 冷热色调方案 ========
        case COLOR_SCHEME_COLD_HOT: {
            const uint32_t seg = 16384; // 65536/4
            const uint32_t seg2= 32768;
            const uint32_t seg3= 49151;
            if(gray < seg) {            // 黑→蓝
                b = (gray * SCALE_B) >> 14; // 16384=2^14
            }
            else if(gray < seg2) {     // 蓝→青
                g = ((gray - seg) * SCALE_G) >> 14;
                b = ((seg2 - gray) * SCALE_B) >> 14;
            }
            else if(gray < seg3) {     // 青→黄
                uint32_t val = gray - seg2;
                r = (val * SCALE_R) >> 14;
                g = SCALE_G;
            }
            else {                      // 黄→红→白
                uint32_t val = gray - seg3;
                g = ((65535 - gray) * SCALE_G) >> 14;
                b = ((gray - seg3) * SCALE_B) >> 14;
                r = SCALE_R;
            }
            break;
        }

        // ======== 铁红色方案 ========
        case COLOR_SCHEME_IRON: {
            // 非线性分段：30%低温区，40%中温区，30%高温区
            const uint32_t low_th  = 19660;  // 0.3*65535
            const uint32_t high_th = 45874;  // 0.7*65535

            if(gray < low_th) {         // 黑→暗红
                r = (gray * SCALE_R) / low_th;
            }
            else if(gray < high_th) {  // 红→橙
                uint32_t val = gray - low_th;
                r = SCALE_R;
                g = (val * SCALE_G) / (high_th - low_th);
            }
            else {                     // 橙→白
                uint32_t val = gray - high_th;
                r = SCALE_R;
                g = SCALE_G;
                b = (val * SCALE_B) / (65535 - high_th);
            }
            break;
        }

        // ======== 灰度方案 ========
        case COLOR_SCHEME_GRAYSCALE: {
            // 绿色通道精度更高（6bit）
            uint8_t gray5  = gray >> 11;        // 5bit
            uint8_t gray6  = gray >> 10;        // 6bit
            r = gray5;
            g = gray6;
            b = gray5;
            break;
        }

        default: // 默认冷热色调
            return Gray16ToRGB565(gray, COLOR_SCHEME_COLD_HOT);
    }

    // 打包为RGB565格式
    return (r << 11) | (g << 5) | b;
}

FRESULT set_bmp_header(FIL *file, char *FILE_NAME)
{
  FRESULT res;
  bmp_all_header_t bmp;
  UINT bytes_written;

  res = f_open(file, FILE_NAME, FA_WRITE | FA_CREATE_ALWAYS);
  if (res != FR_OK)
  {
    return res;
  }

  bmp.file_header.bfType = 0x4D42;
  /* 偏移/大小一律用 sizeof(bmp) 计算：写死 54 而结构体是 70 字节时，
   * 解码器会提前 16 字节（8 个像素）开始读，表现为每行最左侧一列数据错位。 */
  bmp.file_header.bfSize = (uint32_t)sizeof(bmp) + 272U * 204U * 2U;
  bmp.file_header.bfReserved1 = 0;
  bmp.file_header.bfReserved2 = 0;
  bmp.file_header.bfOffBits = (uint32_t)sizeof(bmp);

  bmp.info_header.biSize = 40;
  bmp.info_header.biWidth = 272;
  bmp.info_header.biHeight = -204;
  bmp.info_header.biPlanes = 1;
  bmp.info_header.biBitCount = 16;
  bmp.info_header.biCompression = 3;
  bmp.info_header.biSizeImage = 272 * 204 * 2;
  bmp.info_header.biXPelsPerMeter = 0;
  bmp.info_header.biYPelsPerMeter = 0;
  bmp.info_header.biClrImportant = 0;
  bmp.info_header.biClrUsed = 0;

  bmp.RGB565_mask[0].rgbBlue = 0;
  bmp.RGB565_mask[0].rgbGreen = 0xF8;
  bmp.RGB565_mask[0].rgbRed = 0;
  bmp.RGB565_mask[0].rgbReserved = 0;

  bmp.RGB565_mask[1].rgbBlue = 0xE0;
  bmp.RGB565_mask[1].rgbGreen = 0x07;
  bmp.RGB565_mask[1].rgbRed = 0;
  bmp.RGB565_mask[1].rgbReserved = 0;

  bmp.RGB565_mask[2].rgbBlue = 0x1F;
  bmp.RGB565_mask[2].rgbGreen = 0;
  bmp.RGB565_mask[2].rgbRed = 0;
  bmp.RGB565_mask[2].rgbReserved = 0;

  res = f_write(file, &bmp, sizeof(bmp), &bytes_written);
  if (res != FR_OK)
  {
    (void)f_close(file);
    return res;
  }

  res = (bytes_written == sizeof(bmp)) ? FR_OK : FR_DISK_ERR;
  if (res != FR_OK)
  {
    (void)f_close(file);
  }
  return res;
}

FRESULT set_bmp_write_image(FIL *file, uint16_t *image)
{
  UINT bytes_written;
  FRESULT res = f_write(file, image, 272 * 51 * 2, &bytes_written);

  if ((res == FR_OK) && (bytes_written != (UINT)(272U * 51U * 2U)))
  {
    res = FR_DISK_ERR;   /* 短写同样算失败 */
  }
  return res;
}
