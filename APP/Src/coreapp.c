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

#include "st7789.h"
#include "MLX90640_API.h"
#include "DS3231.h"
#include "bmp.h"
#include "DS3231.h"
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
void set_bmp_header(FIL *file, char *FILE_NAME);
void set_bmp_write_image(FIL *file, uint16_t *image);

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
uint8_t shutter_flag = 0;
FIL bmp_file;
uint8_t color_flag = 0;//色彩方案选择标志位
uint16_t spike_cnt = 0;//本帧被"尖峰抑制"替换掉的像素数（诊断用）

extern struct time now;

char str[50];

void coreapp_init(void)
{
  int8_t ee_err, par_err;

  // 初始化MLX90640
  MLX90640_SetRefreshRate(0x33, 4); //测量速率 1Hz(0~7 对应 0.5,1,2,4,8,16,32,64Hz)
  ee_err = (int8_t)MLX90640_DumpEE(0x33, EE); //读取像素校正参数

  /* 坏点表先整表填成 0xFFFF（即"无坏点"）：MLX90640_BadPixelsCorrection() 用
   * 0xFFFF 作结束标记，万一 EE 读取或参数解析失败，也不会把像素 0 当成坏点。 */
  memset(MLXPars.brokenPixels, 0xFF, sizeof(MLXPars.brokenPixels));
  memset(MLXPars.outlierPixels, 0xFF, sizeof(MLXPars.outlierPixels));
  par_err = (int8_t)MLX90640_ExtractParameters(EE, &MLXPars); //解析校正参数（计算温度时需要）

  /* 恰好 5 个坏点时 API 不会写结束符，这里强制保留最后一个槽位作结束符
   * （代价是最多校正 4 个点），否则校正函数里的 while 会越界读。 */
  MLXPars.brokenPixels[4] = 0xFFFF;
  MLXPars.outlierPixels[4] = 0xFFFF;
  ee_ok = (ee_err == 0) ? 1U : 0U;

  if (ee_err == 0 && par_err == 0) {
    sprintf(str, "MLX90640 Init");
  } else {
    /* -3 ~ -6 是"坏点布局异常"的告警，标定参数本身仍可用，所以只提示不阻断 */
    sprintf(str, "MLX90640 Warn %d/%d", ee_err, par_err);
  }
  ST7789_WriteString(0, 72, str, Font_11x18, BLACK, WHITE);
  // 双线性插值结构体初始化
  bilinearInterp.numCols = 32;
  bilinearInterp.numRows = 24;
  bilinearInterp.pData = temp;
  sprintf(str, "bilinearInterp Init");
  ST7789_WriteString(0, 90, str, Font_11x18, BLACK, WHITE);

  sprintf(str, "CoreApp Init");
  ST7789_WriteString(0, 126, str, Font_11x18, WHITE, BLACK);

  HAL_Delay(1000);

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

void coreapp_loop(void)
{
  int8_t status;
  // 获取数据
  while ((status = MLX90640_GetFrameData(0x33, Frame)) != 0 && status != 1)
  {
    ST7789_WriteString(0, 0, "GetFrameData Failed", Font_11x18, WHITE, BLACK);
    // 添加适当的延时，避免忙等待
    HAL_Delay(1000);
  }

  /* GetFrameData 的返回值就是本次数据的子页号（0 或 1），记下已经收到哪些子页 */
  subpage_mask |= (uint8_t)(1U << (status & 0x01));

  get_time();
  sprintf(str, "%02d-%02d %02d:%02d:%02d", now.mon, now.day, now.hour, now.min, now.sec);
  ST7789_WriteString(0, 0, str, Font_11x18, WHITE, BLACK);

  //色彩映射选择
  if (HAL_GPIO_ReadPin(SW2_LF_GPIO_Port, SW2_LF_Pin) == GPIO_PIN_RESET){
    color_flag++;
    if(color_flag >= COLOR_SCHEME_MAX)color_flag = 0;
  }else if (HAL_GPIO_ReadPin(SW2_RG_GPIO_Port, SW2_RG_Pin) == GPIO_PIN_RESET)
  {
    color_flag--;
    if(color_flag >= COLOR_SCHEME_MAX)color_flag = 2;
  }

  if (HAL_GPIO_ReadPin(SW_OK_GPIO_Port, SW_OK_Pin) == GPIO_PIN_RESET){
    /* PC 已枚举为 U 盘时不要写 Flash：主循环的写操作会被 USB 中断打断，
     * 而 w25qxx_write() 内部的 4 KB 扇区缓冲区是静态的、不可重入，会造成数据错乱。
     * 这也是原 Readme 里“连接PC时读写冲突”的根因。 */
    if (STORAGE_IsUSBConfigured()) {
      ST7789_WriteString(0, 100, "USB connected, skip save", Font_11x18, RED, BLACK);
      HAL_Delay(800);
    } else {
      shutter_flag = 1;
      char file_name[15];
      sprintf(file_name, "%2d%2d%2d.bmp", now.hour, now.min, now.sec);
      set_bmp_header(&bmp_file, file_name);
    }
  }
  Vdd = MLX90640_GetVdd(Frame, &MLXPars); //计算 Vdd（这句可有可无）
  Ta = MLX90640_GetTa(Frame, &MLXPars); //计算实时外壳温度
  Tr = Ta - 8.0; //计算环境温度用于温度补偿
  //手册上说的环境温度可以用外壳温度-8℃
  MLX90640_CalculateTo(Frame, &MLXPars, 0.95, Tr, raw_data); //计算像素点温度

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

  //计算温度最大最小值
  /* 注意：这里必须用两个独立的 if。写成 else if 的话，第一个像素若恰好是最小值，
   * 它会走 max 分支而永远不会参与 min 比较，min_temp 会停留在初值 300，
   * 归一化分母变成负数，整幅图像的伪彩都会错乱。 */
  max_temp = -40, min_temp = 300;
  for (uint16_t i = 0; i < 768; i++)
  {
    if (raw_data[i] > max_temp)max_temp = raw_data[i];
    if (raw_data[i] < min_temp)min_temp = raw_data[i];
  }
  sprintf(str, "max:%.2f'C ", max_temp);
  ST7789_WriteString(170,  0, str, Font_7x10, WHITE, BLACK);
  sprintf(str, "min:%.2f'C ", min_temp);
  ST7789_WriteString(170, 10, str, Font_7x10, WHITE, BLACK);

  /* 诊断：本帧被抑制掉的孤立尖峰数量。
   * 一直为 0 —— 画面没有单点噪声；
   * 偶尔跳 1~2 —— 传输误码或像素抖动，已被抑制；
   * 固定为某个非零值 —— 该像素稳定异常，应从硬件或坏点表上处理。 */
  sprintf(str, "spk:%u ", (unsigned)spike_cnt);
  ST7789_WriteString(0, 226, str, Font_7x10, WHITE, BLACK);


  for (uint8_t h = 0; h < 24; h++)
  {
    for (uint8_t w = 0; w < 32; w++)
    {
      temp[(23-h)*32+w] = raw_data[h*32+w];
    }
  }
  // for (uint8_t h = 0; h < 24; h++)
  // {
  //   for (uint8_t w = 0; w < 32; w++)
  //   {
  //     raw_data[h*32+w] = temp[h*32+w];
  //   }
  // }



  //进行插值处理
  for (uint8_t n = 0; n < 4; n++)
  {
    for (uint16_t h = 0; h < 51; h++)
    {
      for (uint16_t w = 0; w < 272; w++)
      {
        // temp_interp = arm_bilinear_interp_f32(&bilinearInterp, (float)(w / INTERP_COEFF_W), (float)((h + n * (IMAGE_HEIGHT / DEF_SEG)) / INTERP_COEFF_H));
        temp_interp = arm_bilinear_interp_f32(&bilinearInterp, (float)(w / 8.741935f), (float)((h + n * 51) / 8.826086));
        temp_norma = (uint16_t)((temp_interp - min_temp) / (max_temp - min_temp) * 65535);
        // GrayToPseColor(temp_norma, 3, &R, &G, &B);
        // union_color_t.r = R;
        // union_color_t.g = G;
        // union_color_t.b = B;
        // image_data[h * 272 + w] = union_color_t.raw;
        image_data[h * 272 + w] = Gray16ToRGB565(temp_norma, color_flag);
        image_data[h * 272 + w] = (image_data[h * 272 + w] << 8 | image_data[h * 272 + w] >> 8);
      }
    }
    ST7789_DrawImage(0, n * 51 + 20, 272, 51, image_data);
    for (uint16_t i = 0; i < 13872; i++)
    {
      image_data[i] = (image_data[i] << 8 | image_data[i] >> 8);
    }

    if(shutter_flag == 1)set_bmp_write_image(&bmp_file,image_data);
  }
  if(shutter_flag == 1){
    f_close(&bmp_file);
    sprintf(str,"Save Success!");
    ST7789_WriteString(0, 100, str, Font_11x18, WHITE, BLACK);
    HAL_Delay(1000);
    shutter_flag = 0;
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

void set_bmp_header(FIL *file, char *FILE_NAME)
{
  FRESULT res;
  bmp_all_header_t bmp;
  UINT bytes_written;  // 写入的字节数
  UINT bytes_read;     // 读取的字节数
  char read_buffer[100];  // 读取缓冲区
  char str[256];

  res = f_open(file, FILE_NAME, FA_WRITE | FA_CREATE_ALWAYS);
  if (res == FR_OK) {
    sprintf(str,"File created successfully.");
    ST7789_WriteString(0,100,str,Font_11x18,WHITE,BLACK);
  } else {
    sprintf(str,"Failed to create file.Error:%d",res);
    ST7789_WriteString(0,100,str,Font_11x18,WHITE,BLACK);
    shutter_flag = 0;
    HAL_Delay(1000);
    return;
  }

  bmp.file_header.bfType = 0x4D42;
  bmp.file_header.bfSize = 54 + 272 * 204 * 2;
  bmp.file_header.bfReserved1 = 0;
  bmp.file_header.bfReserved2 = 0;
  bmp.file_header.bfOffBits = 54;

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
  bmp.RGB565_mask[0].rgbGreen =0xF8;
  bmp.RGB565_mask[0].rgbRed = 0;
  bmp.RGB565_mask[0].rgbReserved = 0;

  bmp.RGB565_mask[1].rgbBlue = 0XE0;
  bmp.RGB565_mask[1].rgbGreen = 0X07;
  bmp.RGB565_mask[1].rgbRed = 0;
  bmp.RGB565_mask[1].rgbReserved = 0;

  bmp.RGB565_mask[2].rgbBlue = 0x1F;
  bmp.RGB565_mask[2].rgbGreen = 0;
  bmp.RGB565_mask[2].rgbRed = 0;
  bmp.RGB565_mask[2].rgbReserved = 0;

  res = f_write(file, &bmp, sizeof(bmp), &bytes_written);
  if (res == FR_OK) {
    sprintf(str,"File written successfully.");
    ST7789_WriteString(0,118,str, Font_11x18, WHITE, BLACK);
  } else {
    sprintf(str,"Failed to write file.Error:%d",res);
    ST7789_WriteString(0,118,str, Font_11x18, WHITE, BLACK);
    shutter_flag = 0;
    f_close(file);
    HAL_Delay(1000);
    return;
  }
}

void set_bmp_write_image(FIL *file, uint16_t *image)
{
  UINT bytes_written;  // 写入的字节数
  FRESULT res;
  res = f_write(file, image, 272 * 51 * 2, &bytes_written);
  if (res == FR_OK)
  {
    sprintf(str,"Write file successfully.");
    ST7789_WriteString(0,136,str, Font_11x18, WHITE, BLACK);
  } else{
    sprintf(str,"Failed to write file.Error:%d",res);
    ST7789_WriteString(0,136,str, Font_11x18, WHITE, BLACK);
    f_close(file);
    shutter_flag = 0;
    HAL_Delay(1000);
    return;
  }

}
