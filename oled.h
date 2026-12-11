/**
  ******************************************************************************
  * @file    oled.h
  * @brief   SSD1306 128x64 mono OLED, 8x16 ASCII text, 1 KB frame buffer
  *
  * Coordinate system: x = 0..127 (pixel column), line = 0..3 (text line,
  * 16 pixels high). 16 characters per line, 4 lines.
  ******************************************************************************
  */
#ifndef __OLED_H
#define __OLED_H

#include "stm32f10x.h"

#define OLED_WIDTH      128
#define OLED_HEIGHT     64
#define OLED_TEXT_LINES 4       /* 4 lines x 16 chars of 8x16 text */

/* Init the I2C bus + panel. 0 = ok, other = I2C error (see oled_i2c.h) */
uint8_t OLED_Init(void);

/* Clear the frame buffer (does not touch the panel) */
void    OLED_ClearBuffer(void);

/* Push the whole 1 KB frame buffer to the panel. 0 = ok */
uint8_t OLED_Refresh(void);

/* Clear the frame buffer and push it (screen goes blank). 0 = ok */
uint8_t OLED_Clear(void);

/* Text drawing: only writes to RAM, call OLED_Refresh() to see it */
void OLED_ClearLine (uint8_t line);
void OLED_ShowChar  (uint8_t x, uint8_t line, char ch);
void OLED_ShowString(uint8_t x, uint8_t line, const char *str);
void OLED_ShowChar2x  (uint8_t x, uint8_t y, char ch);
void OLED_ShowString2x(uint8_t x, uint8_t y, const char *str);
void OLED_ShowInt   (uint8_t x, uint8_t line, int32_t num);
void OLED_ShowFix1  (uint8_t x, uint8_t line, int32_t x10);   /* 253 -> "25.3" */
void OLED_ShowHexBytes(uint8_t x, uint8_t line, const uint8_t *buf, uint8_t len);

/* Border + text test pattern, useful to check wiring/init */
void OLED_TestPattern(void);

/* Diagnostics */
void    OLED_Fill(uint8_t pattern);        /* fill the GRAM with a byte */
void    OLED_AllOn(uint8_t on);            /* 1 = 0xA5 (all pixels on), 0 = 0xA4 */

/* Last I2C error code of the most recent panel access (0 = ok) */
uint8_t OLED_GetError(void);

#endif /* __OLED_H */
