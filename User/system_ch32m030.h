/********************************** (C) COPYRIGHT *******************************
 * File Name          : system_ch32m030.h
 * Author             : WCH
 * Version            : V1.0.0
 * Date               : 2024/09/01
 * Description        : CH32M030 Device Peripheral Access Layer System Header File.
*********************************************************************************
* Copyright (c) 2021 Nanjing Qinheng Microelectronics Co., Ltd.
* Attention: This software (modified or not) and binary are used for 
* microcontroller manufactured by Nanjing Qinheng Microelectronics.
*******************************************************************************/
#ifndef __SYSTEM_CH32M030_H 
#define __SYSTEM_CH32M030_H

#ifdef __cplusplus
 extern "C" {
#endif 

/* Select the board clock at compile time. */
//#define SYSCLK_FREQ_HSE       HSE_VALUE
//#define SYSCLK_FREQ_24MHz_HSE 24000000u
//#define SYSCLK_FREQ_48MHz_HSE 48000000u
#define SYSCLK_FREQ_72MHz_HSE   72000000u
//#define SYSCLK_FREQ_HSI       HSI_VALUE
//#define SYSCLK_FREQ_24MHz_HSI 24000000u
//#define SYSCLK_FREQ_48MHz_HSI 48000000u
//#define SYSCLK_FREQ_72MHz_HSI 72000000u

#if defined(SYSCLK_FREQ_HSE)
#define SystemCoreClock SYSCLK_FREQ_HSE
#elif defined(SYSCLK_FREQ_24MHz_HSE)
#define SystemCoreClock SYSCLK_FREQ_24MHz_HSE
#elif defined(SYSCLK_FREQ_48MHz_HSE)
#define SystemCoreClock SYSCLK_FREQ_48MHz_HSE
#elif defined(SYSCLK_FREQ_72MHz_HSE)
#define SystemCoreClock SYSCLK_FREQ_72MHz_HSE
#elif defined(SYSCLK_FREQ_HSI)
#define SystemCoreClock SYSCLK_FREQ_HSI
#elif defined(SYSCLK_FREQ_24MHz_HSI)
#define SystemCoreClock SYSCLK_FREQ_24MHz_HSI
#elif defined(SYSCLK_FREQ_48MHz_HSI)
#define SystemCoreClock SYSCLK_FREQ_48MHz_HSI
#elif defined(SYSCLK_FREQ_72MHz_HSI)
#define SystemCoreClock SYSCLK_FREQ_72MHz_HSI
#else
#define SystemCoreClock HSI_VALUE
#endif

/* System_Exported_Functions */  
extern void SystemInit(void);
extern void SystemCoreClockUpdate(void);  /* Compatibility no-op for a fixed clock. */

#ifdef __cplusplus
}
#endif

#endif /*__CH32M030_SYSTEM_H */



