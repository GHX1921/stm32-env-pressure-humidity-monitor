/**
  ******************************************************************************
  * @file    oled.c
  * @brief   SSD1306 128x64 OLED driver (page addressing mode, 1 KB GRAM)
  *
  * Panel: HS96L03W2C03 / 0.96" 128x64 white, 4 pin I2C module, SSD1306.
  * I2C address 0x3C (write byte 0x78). Internal charge pump must be enabled
  * (0x8D 0x14), otherwise the panel stays black even though I2C ACKs.
  ******************************************************************************
  */
#include "oled.h"
#include "oled_i2c.h"
#include "font8x16.h"

/* 8 pages x 128 columns, one bit per pixel, bit0 = top row of the page */
static uint8_t s_gram[8][128];
static uint8_t s_err = 0;

/* control byte: 0x00 = command stream, 0x40 = data stream */
static uint8_t oled_cmd(uint8_t c)
{
    uint8_t rc = OLED_I2C_WriteByte(0x00, c);
    if (rc)
    {
        s_err = rc;
    }
    return rc;
}

uint8_t OLED_GetError(void)
{
    return s_err;
}

void OLED_Fill(uint8_t pattern)
{
    uint8_t p;
    uint8_t c;

    for (p = 0; p < 8; p++)
    {
        for (c = 0; c < 128; c++)
        {
            s_gram[p][c] = pattern;
        }
    }
}

/* 0xA5 / 0xA4: force all pixels on / follow RAM.
 * Use for diagnostics: if 0xA5 makes the panel white, the panel, the charge
 * pump and the I2C link are fine and only the RAM addressing is suspect. */
void OLED_AllOn(uint8_t on)
{
    oled_cmd(on ? 0xA5 : 0xA4);
}

void OLED_ClearBuffer(void)
{
    uint8_t p;
    uint8_t c;

    for (p = 0; p < 8; p++)
    {
        for (c = 0; c < 128; c++)
        {
            s_gram[p][c] = 0x00;
        }
    }
}

uint8_t OLED_Init(void)
{
    uint8_t tries;

    OLED_I2C_Init();
    s_err = 0;

    /* module power-on: internal DC/DC + reset RC need some time */
    OLED_DelayMs(200);

    /* address: 0x3C (write 0x78) normally, 0x3D (write 0x7A) if SA0 is high.
     * Some modules need 2-3 attempts before they answer after power up. */
    for (tries = 0; tries < 3; tries++)
    {
        if (OLED_I2C_SetAddr(OLED_I2C_ADDR) == 0)
        {
            break;
        }
        if (OLED_I2C_SetAddr(OLED_I2C_ADDR + 2) == 0)
        {
            break;
        }
        OLED_DelayMs(50);
    }
    if (tries == 3)
    {
        s_err = 1;                  /* nobody ACKed on 0x3C or 0x3D */
        return 1;
    }

    oled_cmd(0xAE);         /* display off */

    oled_cmd(0xD5); oled_cmd(0x80);   /* clock divide / osc freq */
    oled_cmd(0xA8); oled_cmd(0x3F);   /* multiplex ratio 1/64 */
    oled_cmd(0xD3); oled_cmd(0x00);   /* display offset 0 */
    oled_cmd(0x40);                   /* start line 0 */
    oled_cmd(0x8D); oled_cmd(0x14);   /* charge pump ON  <== essential */
    oled_cmd(0x20); oled_cmd(0x02);   /* page addressing mode */
    oled_cmd(0xA1);                   /* segment remap: column 127 -> SEG0 */
    oled_cmd(0xC8);                   /* COM scan direction remapped */
    oled_cmd(0xDA); oled_cmd(0x12);   /* COM pins: alternative, no L/R remap */
    oled_cmd(0x81); oled_cmd(0xCF);   /* contrast */
    oled_cmd(0xD9); oled_cmd(0xF1);   /* pre-charge period */
    oled_cmd(0xDB); oled_cmd(0x30);   /* VCOMH deselect */
    oled_cmd(0xA4);                   /* display follows RAM contents */
    oled_cmd(0xA6);                   /* normal (not inverted) */
    oled_cmd(0x2E);                   /* deactivate scrolling */

    OLED_ClearBuffer();
    OLED_Refresh();

    oled_cmd(0xAF);         /* display on */

    return s_err;
}

uint8_t OLED_Clear(void)
{
    uint8_t rc;

    OLED_ClearBuffer();
    rc = OLED_Refresh();
    return rc ? rc : s_err;
}

uint8_t OLED_Refresh(void)
{
    uint8_t page;
    uint8_t rc = 0;

    s_err = 0;

    for (page = 0; page < 8; page++)
    {
        rc |= oled_cmd((uint8_t)(0xB0 | page));   /* set page start address */
        rc |= oled_cmd(0x00);                     /* low  column 0 */
        rc |= oled_cmd(0x10);                     /* high column 0 */

        if (OLED_I2C_Write(0x40, &s_gram[page][0], 128))
        {
            s_err = 3;
            rc = 1;
            break;
        }
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/*  text                                                               */
/* ------------------------------------------------------------------ */
/* Pixel helper used by the 2x renderer. */
static void oled_set_px(uint8_t x, uint8_t y, uint8_t on)
{
    if ((x >= 128) || (y >= 64))
    {
        return;
    }
    if (on)
    {
        s_gram[y >> 3][x] |= (uint8_t)(1u << (y & 7));
    }
    else
    {
        s_gram[y >> 3][x] &= (uint8_t)~(1u << (y & 7));
    }
}

/* 16x32 text: each source pixel becomes a 2x2 block, y is a pixel row.
 * Font layout is column major: g[0..7] = page0 columns (rows 0..7),
 * g[8..15] = page1 columns (rows 8..15), bit0 = top row of the page. */
void OLED_ShowChar2x(uint8_t x, uint8_t y, char ch)
{
    const uint8_t *g;
    uint8_t c;
    uint8_t r;

    if ((ch < 0x20) || (ch > 0x7E))
    {
        ch = '?';
    }
    g = Font8x16[(uint8_t)ch - 0x20];

    for (c = 0; c < 8; c++)
    {
        for (r = 0; r < 8; r++)
        {
            uint8_t lo = (uint8_t)((g[c] >> r) & 1u);
            uint8_t hi = (uint8_t)((g[8 + c] >> r) & 1u);

            oled_set_px((uint8_t)(x + c * 2u),     (uint8_t)(y + r * 2u),      lo);
            oled_set_px((uint8_t)(x + c * 2u + 1), (uint8_t)(y + r * 2u),      lo);
            oled_set_px((uint8_t)(x + c * 2u),     (uint8_t)(y + r * 2u + 1),  lo);
            oled_set_px((uint8_t)(x + c * 2u + 1), (uint8_t)(y + r * 2u + 1),  lo);

            oled_set_px((uint8_t)(x + c * 2u),     (uint8_t)(y + 16u + r * 2u),     hi);
            oled_set_px((uint8_t)(x + c * 2u + 1), (uint8_t)(y + 16u + r * 2u),     hi);
            oled_set_px((uint8_t)(x + c * 2u),     (uint8_t)(y + 16u + r * 2u + 1), hi);
            oled_set_px((uint8_t)(x + c * 2u + 1), (uint8_t)(y + 16u + r * 2u + 1), hi);
        }
    }
}

void OLED_ShowString2x(uint8_t x, uint8_t y, const char *str)
{
    while (*str != '\0')
    {
        OLED_ShowChar2x(x, y, *str);
        x = (uint8_t)(x + 16u);
        str++;
    }
}

void OLED_ClearLine(uint8_t line)
{
    uint8_t x;

    if (line >= OLED_TEXT_LINES)
    {
        return;
    }
    for (x = 0; x < 128; x++)
    {
        s_gram[line * 2][x]     = 0x00;
        s_gram[line * 2 + 1][x] = 0x00;
    }
}

void OLED_ShowChar(uint8_t x, uint8_t line, char ch)
{
    const uint8_t *g;
    uint8_t i;

    if (line >= OLED_TEXT_LINES || x > (OLED_WIDTH - 8))
    {
        return;
    }
    if ((ch < 0x20) || (ch > 0x7E))
    {
        ch = '?';
    }

    g = Font8x16[(uint8_t)ch - 0x20];
    for (i = 0; i < 8; i++)
    {
        s_gram[line * 2][x + i]     = g[i];        /* rows 0..7  */
        s_gram[line * 2 + 1][x + i] = g[8 + i];    /* rows 8..15 */
    }
}

void OLED_ShowString(uint8_t x, uint8_t line, const char *str)
{
    while ((*str != '\0') && (x <= (OLED_WIDTH - 8)))
    {
        OLED_ShowChar(x, line, *str);
        x = (uint8_t)(x + 8);
        str++;
    }
}

void OLED_ShowInt(uint8_t x, uint8_t line, int32_t num)
{
    char     buf[12];
    uint8_t  n = 0;
    uint8_t  i;
    uint32_t v;
    uint8_t  neg = 0;

    if (num < 0)
    {
        neg = 1;
        v = (uint32_t)(-(num + 1)) + 1u;   /* safe for INT32_MIN */
    }
    else
    {
        v = (uint32_t)num;
    }

    do
    {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while ((v != 0u) && (n < 10));

    if (neg)
    {
        buf[n++] = '-';
    }

    for (i = 0; i < (n / 2); i++)
    {
        char t = buf[i];
        buf[i] = buf[n - 1 - i];
        buf[n - 1 - i] = t;
    }
    buf[n] = '\0';

    OLED_ShowString(x, line, buf);
}

void OLED_ShowFix1(uint8_t x, uint8_t line, int32_t x10)
{
    char     buf[14];
    uint8_t  n = 0;
    uint8_t  i;
    uint32_t v;
    uint8_t  neg = 0;
    int32_t  ip;
    uint8_t  dp;

    if (x10 < 0)
    {
        neg = 1;
        v = (uint32_t)(-(x10 + 1)) + 1u;
    }
    else
    {
        v = (uint32_t)x10;
    }

    ip = (int32_t)(v / 10u);
    dp = (uint8_t)(v % 10u);

    do
    {
        buf[n++] = (char)('0' + (ip % 10));
        ip /= 10;
    } while ((ip != 0) && (n < 10));

    if (neg)
    {
        buf[n++] = '-';
    }

    for (i = 0; i < (n / 2); i++)
    {
        char t = buf[i];
        buf[i] = buf[n - 1 - i];
        buf[n - 1 - i] = t;
    }

    buf[n++] = '.';
    buf[n++] = (char)('0' + dp);
    buf[n] = '\0';

    OLED_ShowString(x, line, buf);
}

void OLED_ShowHexBytes(uint8_t x, uint8_t line, const uint8_t *buf, uint8_t len)
{
    static const char hex[] = "0123456789ABCDEF";
    char     out[3];
    uint8_t  i;

    for (i = 0; i < len; i++)
    {
        out[0] = hex[(buf[i] >> 4) & 0x0F];
        out[1] = hex[buf[i] & 0x0F];
        out[2] = '\0';
        if (x > (OLED_WIDTH - 16))
        {
            break;
        }
        OLED_ShowString(x, line, out);
        x = (uint8_t)(x + 16);
    }
}

void OLED_TestPattern(void)
{
    uint8_t p;
    uint8_t c;

    OLED_ClearBuffer();

    /* 1 px border */
    for (c = 0; c < 128; c++)
    {
        s_gram[0][c] |= 0x01;
        s_gram[7][c] |= 0x80;
    }
    for (p = 0; p < 8; p++)
    {
        s_gram[p][0]   |= 0xFF;
        s_gram[p][127] |= 0xFF;
    }

    OLED_ShowString(16, 1, "OLED  OK");
    OLED_ShowString(16, 2, "128x64 I2C");
    OLED_Refresh();
}
