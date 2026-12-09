/**
 * @file coreapp.h
 * @author 星痕迷鹿 (ZhangHan8233@outlook.com)
 * @brief 核心任务h文件
 * @version 0.1
 * @date 2025-03-07
 *
 * @copyright Copyright (c) 2025
 *
 */

#ifndef __COREAPP_H__
#define __COREAPP_H__

#include <stdint.h>


void coreapp_init(void);
void coreapp_loop(void);

/* 开机画面：main() 里在 ST7789_Init() 之后调用 splash_begin()，
 * 之后每完成一步初始化就调用 splash_step(进度0~100, "状态")。
 * 这样从亮屏到出图是一条连续的进度条，而不是一堆调试字符。 */
void splash_begin(void);
void splash_step(uint8_t pct, const char *msg);

/* 按键扫描：由 SysTick_Handler（1 kHz）调用，主循环只取事件。 */
void btn_scan_isr(void);

#endif
