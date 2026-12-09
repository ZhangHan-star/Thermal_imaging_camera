/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2025 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "dma.h"
#include "fatfs.h"
#include "i2c.h"
#include "spi.h"
#include "tim.h"
#include "usart.h"
#include "usb_device.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "coreapp.h"
#include "w25qxx.h"
#include "st7789.h"
#include "DS3231.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
W25QXX_HandleTypeDef w25q64;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_I2C1_Init();
  MX_I2C2_Init();
  MX_SPI1_Init();
  MX_FATFS_Init();
  /* ⚠ CubeMX 会在这里生成 MX_USB_DEVICE_Init()，但它此时早于 MX_SPI2_Init()，
   *   而且 W25Qxx / FatFs 都还没初始化 —— 主机会把 U 盘认成"请插入磁盘"。
   *   本工程的 USB 启动放在下面 USER CODE 2 里、Flash 与 FatFs 就绪之后。
   *   **每次用 CubeMX 重新生成代码后，都要把这一行删掉。** */
  MX_SPI2_Init();
  MX_TIM12_Init();
  MX_USART1_UART_Init();
  /* USER CODE BEGIN 2 */

  // Writetime(DS3231_YEAR_REG,25);
  // Writetime(DS3231_MONTH_CENTURY_REG,3);
  // Writetime(DS3231_DAY_REG,7);
  // Writetime(DS3231_DATE_REG,16);
  // Writetime(DS3231_HOUR_REG,17);
  // Writetime(DS3231_MINUTES_REG,21);
  // Writetime(DS3231_SECONDS_REG,00);

  /* 第一件事先关背光：从复位到开机画面画好之前，面板上不管显示什么
   * （上一次复位前的残影、复位后的空白）都不会被看到，彻底消掉开机闪屏。
   * 画面在 splash_begin() 里画完后会自动打开背光。 */
  HAL_GPIO_WritePin(ST7789_BLK_GPIO_Port, ST7789_BLK_Pin, GPIO_PIN_RESET);

  HAL_Delay(40);
  char buf[256];
  // 初始化屏幕
  ST7789_Init();

  /* 亮屏就出开机画面，之后每完成一步初始化就推进进度条 */
  splash_begin();

  splash_step(8, "INITIALIZING FLASH...");
  w25qxx_init(&w25q64, &hspi2, SPI2_CS_GPIO_Port, SPI2_CS_Pin);
  if (w25q64.device_id != 0x00 && w25q64.device_id != 0xFF) {
    sprintf(buf, "FLASH OK - ID 0x%04x", (unsigned)w25q64.device_id);
  }else {
    sprintf(buf, "FLASH NOT FOUND");
  }
  splash_step(18, buf);

  HAL_Delay(20);   /* 原来是 1000 ms，只是为了让调试字符多停一会儿 */

  FRESULT res;
  splash_step(24, "MOUNTING FATFS...");
  res = f_mount(&USERFatFS, "0:", 1);
  if (res == FR_OK) {
    splash_step(30, "FATFS MOUNTED");
  }
  else {
    sprintf(buf, "FATFS MOUNT FAILED %d", (int)res);
    splash_step(30, buf);
  }

  /* USB 必须放在 W25Qxx 与 FatFs 就绪之后再启动：主机枚举完成后会立刻请求分区表，
   * 此时介质若尚未初始化会返回 Not Ready，Windows 便缓存为“请插入磁盘”，
   * 需要重新插拔才能恢复。原顺序里这个调用位于外设初始化块中，早于 MX_SPI2_Init()。
   * 注意：用 CubeMX 重新生成代码时它会把这个调用加回上面的初始化块，需人工确认。 */
  MX_USB_DEVICE_Init();

  coreapp_init();


  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    coreapp_loop();
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 6;
  RCC_OscInitStruct.PLL.PLLN = 168;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 7;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
