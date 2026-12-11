/**
  ******************************************************************************
  * @file    oled_i2c.h
  * @brief   Software I2C (bit-bang) master for SSD1306 OLED, STM32F103 StdPeriph
  *
  * Wiring (STM32F103C8T6 industrial board):
  *   OLED pin 1 GND -> J7 pin 2  (GND)
  *   OLED pin 2 VCC -> J7 pin 1  (+3.3V)   <-- 3.3V ONLY, never 5V
  *   OLED pin 3 SCL -> J7 pin 9  (PB6)
  *   OLED pin 4 SDA -> J7 pin 10 (PB7)
  *
  * Bus: 100 kHz default, ~5 us half period. The pins are switched between
  * "input pull-up" (release, weak internal pull-up) and "open drain" (drive low).
  * That way the bus still works without external pull-ups; if you add 2 x 4.7k
  * to +3.3V you can lower OLED_I2C_DELAY_US to 2 for ~250 kHz.
  ******************************************************************************
  */
#ifndef __OLED_I2C_H
#define __OLED_I2C_H

#include "stm32f10x.h"

/* ---------------- user configuration ---------------- */
#define OLED_SCL_PORT       GPIOB
#define OLED_SCL_PIN        GPIO_Pin_6      /* J7 pin 9  */
#define OLED_SDA_PORT       GPIOB
#define OLED_SDA_PIN        GPIO_Pin_7      /* J7 pin 10 */
#define OLED_GPIO_CLK       RCC_APB2Periph_GPIOB

/* SSD1306 7-bit address is 0x3C, the 8-bit write address is 0x78.
 * The module's D/C# pin (SA0) is tied low on this 4-pin board. */
#define OLED_I2C_ADDR       0x78

/* half bit time in us: 5 -> ~100 kHz, 2 -> ~250 kHz, 1 -> ~400 kHz (needs 4.7k) */
#define OLED_I2C_DELAY_US   5

/* ---------------- API ---------------- */
uint8_t OLED_I2C_Init(void);        /* 0 = ok                       */
void    OLED_DelayMs(uint32_t ms);  /* DWT based, safe before scheduler */
uint8_t OLED_I2C_Probe(uint8_t a);  /* 0 = device ACKed at address a */
uint8_t OLED_I2C_SetAddr(uint8_t a);/* select address, returns probe result */
uint8_t OLED_I2C_GetAddr(void);     /* current 8-bit write address           */
void    OLED_I2C_ReadLines(uint8_t *scl, uint8_t *sda); /* idle levels, 1 = high */
void    OLED_I2C_UsePins(uint16_t scl_pin, uint16_t sda_pin);
uint8_t OLED_I2C_Autodetect(uint8_t *addr, uint8_t *swapped); /* 0 = found */
uint8_t OLED_I2C_Write(uint8_t ctrl, const uint8_t *buf, uint16_t len);
uint8_t OLED_I2C_WriteByte(uint8_t ctrl, uint8_t dat);

#endif /* __OLED_I2C_H */
