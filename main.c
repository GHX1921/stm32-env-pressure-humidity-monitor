/**
  ******************************************************************************
  * @file    main.c
  * @brief   DHT11 + ADC voltage + SSD1306 OLED (software I2C) demo
  *
  * Layout on the 128x64 panel (8x16 font, 16 chars per line):
  *   line 0 :  T: 25.3 C     temperature
  *   line 1 :  H: 60.2 %     relative humidity
  *   line 2 :  V: 3.28 V     voltage on ADC1 channel 0 (PA0)
  *   line 3 :  only used to report an OLED I2C failure
  *
  * FreeRTOS tasks:
  *   DISP  (prio 3, 384 words) : DHT11 + ADC -> OLED, UART log, every 2 s
  *   LED14 (prio 2, 128 words) : PB14 blink 500 ms
  *   LED15 (prio 1, 128 words) : PB15 blink 1000 ms
  *
  * Wiring:
  *   DHT11 : VCC->J7-1(3V3)  GND->J7-2  DATA->J7-8(PB5)
  *   OLED  : VCC->J7-1(3V3)  GND->J7-2  SCL ->J7-9(PB6)  SDA ->J7-10(PB7)
  *   ADC   : PA0 (J6-3)      input range 0..3.3 V, never feed 5 V directly
  *   UART  : PA9 TX / PA10 RX, 115200 8N1
  ******************************************************************************
  */
#include "stm32f10x.h"
#include "FreeRTOS.h"
#include "task.h"
#include "usart1.h"
#include "dht11.h"
#include "adc.h"
#include "oled.h"
#include "oled_i2c.h"
#include <stdio.h>

#define APP_BUILD_TAG   "T/H/V v6"
#define OLED_SELFTEST   0   /* 1 = I2C scan + white/black panel tests at boot */

/* ---- ADC scaling ---------------------------------------------------------
 * ADC1 runs free in continuous mode, DMA1_Channel1 copies the result into
 * ADC_ConvertedValue (0..4095 for 0..3.3 V).
 * If the voltage you measure goes through a resistor divider, set the two
 * numbers below to its ratio, e.g. 10k/10k -> TOP 2000, BOT 1000 (0..6.6 V).
 */
#define ADC_VREF_MV     3300u
#define ADC_FULL_SCALE  4095u
#define ADC_DIV_TOP     1000u
#define ADC_DIV_BOT     1000u

extern __IO u16 ADC_ConvertedValue;             /* defined in adc.c */

/* ------------------------------------------------------------------ */
/*  on board LEDs: PB14 / PB15, active low                             */
/* ------------------------------------------------------------------ */
static void LED_GPIO_Init(void)
{
    GPIO_InitTypeDef g;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);

    g.GPIO_Pin   = GPIO_Pin_14 | GPIO_Pin_15;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Mode  = GPIO_Mode_Out_PP;
    GPIO_Init(GPIOB, &g);

    GPIO_SetBits(GPIOB, GPIO_Pin_14 | GPIO_Pin_15);
}

static void TaskLedPB14(void *pvArg)
{
    (void)pvArg;
    for (;;)
    {
        GPIO_ResetBits(GPIOB, GPIO_Pin_14);
        vTaskDelay(500);
        GPIO_SetBits(GPIOB, GPIO_Pin_14);
        vTaskDelay(500);
    }
}

static void TaskLedPB15(void *pvArg)
{
    (void)pvArg;
    for (;;)
    {
        GPIO_ResetBits(GPIOB, GPIO_Pin_15);
        vTaskDelay(1000);
        GPIO_SetBits(GPIOB, GPIO_Pin_15);
        vTaskDelay(1000);
    }
}

/* ------------------------------------------------------------------ */
/*  DHT11 + ADC -> OLED task                                           */
/* ------------------------------------------------------------------ */
static const char *dht11_err_str(uint8_t code)
{
    switch (code)
    {
        case DHT11_OK:            return "OK";
        case DHT11_ERR_NO_RESP:   return "NO_RESP";
        case DHT11_ERR_TIMEOUT:   return "TIMEOUT";
        case DHT11_ERR_CHECKSUM:  return "CHECKSUM";
        case DHT11_ERR_NO_DWT:    return "NO_DWT";
        default:                  return "UNKNOWN";
    }
}

/* raw ADC value -> millivolts, divider corrected */
static uint32_t adc_to_mv(void)
{
    uint32_t raw = (uint32_t)ADC_ConvertedValue;
    uint32_t mv;

    if (raw > ADC_FULL_SCALE)
    {
        raw = ADC_FULL_SCALE;
    }
    mv = (raw * ADC_VREF_MV) / ADC_FULL_SCALE;
    mv = (mv * ADC_DIV_TOP) / ADC_DIV_BOT;

    return mv;
}

static void TaskDisplay(void *pvArg)
{
    DHT11_Data_TypeDef d;
    uint8_t  ret;
    uint32_t mv;
    char     buf[24];

    (void)pvArg;

    /* sensors must settle after power up */
    vTaskDelay(1000);

    printf("\r\n===== %s, build %s %s =====\r\n", APP_BUILD_TAG, __DATE__, __TIME__);

    /* ---------------- OLED ---------------- */
    {
        uint8_t sc;
        uint8_t sd;
        uint8_t det_addr = 0;
        uint8_t det_swap = 0;
        uint8_t det_rc;

        OLED_I2C_Init();
        OLED_I2C_ReadLines(&sc, &sd);
        printf("idle lines: SCL=%u SDA=%u  (both 1 = pulled up, ok)\r\n", sc, sd);

        det_rc = OLED_I2C_Autodetect(&det_addr, &det_swap);
        if (det_rc == 0)
        {
            printf("autodetect: %s, addr=0x%02X -> device answered\r\n",
                   det_swap ? "SDA/SCL CABLES ARE SWAPPED" : "normal", det_addr);
        }
        else
        {
            printf("autodetect: nothing on PB6/PB7 in either orientation\r\n");
        }
    }

    ret = OLED_Init();
    printf("OLED_Init   rc=%u  (I2C err=%u, 0=ok, addr=0x%02X)\r\n",
           ret, OLED_GetError(), OLED_I2C_GetAddr());

#if OLED_SELFTEST
    {
        uint8_t a;
        uint8_t found = 0;

        printf("I2C scan:");
        for (a = 0x08; a < 0x78; a++)
        {
            if (OLED_I2C_Probe((uint8_t)(a << 1)) == 0)
            {
                printf(" 0x%02X", a);
                found = 1;
            }
        }
        printf(found ? "\r\n" : " none\r\n");

        printf("test1: 0xA5 all pixels ON (2s)\r\n");
        OLED_AllOn(1);
        vTaskDelay(2000);

        printf("test2: 0xA4 + RAM=0xFF (2s)\r\n");
        OLED_AllOn(0);
        OLED_Fill(0xFF);
        OLED_Refresh();
        vTaskDelay(2000);

        printf("test3: RAM=0x00 (0.5s)\r\n");
        OLED_Fill(0x00);
        OLED_Refresh();
        vTaskDelay(500);
    }
#endif

    /* ---- idle screen: three value lines, nothing else ---- */
    OLED_Clear();
    OLED_ShowString(0, 0, "T:  --.- C");
    OLED_ShowString(0, 1, "H:  --.- %");
    OLED_ShowString(0, 2, "V:  --.- V");
    if (ret != 0)
    {
        /* 1=address NACK, 2/3=data NACK  -> wiring / 3.3 V / pull-up problem */
        OLED_ShowString(0, 3, "OLED I2C FAIL");
    }
    OLED_Refresh();

    /* ---------------- DHT11 ---------------- */
    ret = DHT11_Init();
    printf("DHT11_Init  rc=%u\r\n", ret);

    for (;;)
    {
        ret = DHT11_Read(&d);

        if (ret == DHT11_OK)
        {
            if (d.temp_dec & 0x80)      /* negative temperature */
            {
                snprintf(buf, sizeof(buf), "T:-%2u.%u C",
                         (unsigned)d.temp_int, (unsigned)(d.temp_dec & 0x7F));
            }
            else
            {
                snprintf(buf, sizeof(buf), "T:%3u.%u C",
                         (unsigned)d.temp_int, (unsigned)d.temp_dec);
            }
            OLED_ShowString(0, 0, buf);

            snprintf(buf, sizeof(buf), "H:%3u.%u %%",
                     (unsigned)d.humi_int, (unsigned)d.humi_dec);
            OLED_ShowString(0, 1, buf);

            printf("Humi: %u.%u %%RH   Temp: %s%u.%u C   raw=%02X %02X %02X %02X %02X\r\n",
                   (unsigned)d.humi_int, (unsigned)d.humi_dec,
                   (d.temp_dec & 0x80) ? "-" : "",
                   (unsigned)d.temp_int,
                   (unsigned)(d.temp_dec & 0x7F),
                   DHT11_RawBuf[0], DHT11_RawBuf[1], DHT11_RawBuf[2],
                   DHT11_RawBuf[3], DHT11_RawBuf[4]);
        }
        else
        {
            /* no screen clutter: the last good values stay, the UART tells why */
            printf("DHT11 read failed, code=%u (%s)\r\n",
                   (unsigned)ret, dht11_err_str(ret));
        }

        /* ---- voltage: ADC1 free runs, just read the last result ---- */
        mv = adc_to_mv();
        snprintf(buf, sizeof(buf), "V:%u.%02u V",
                 (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 10u));
        OLED_ShowString(0, 2, buf);

        OLED_Refresh();

        printf("V=%u.%02u V (ADC raw=%u)\r\n",
               (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 10u),
               (unsigned)ADC_ConvertedValue);

        vTaskDelay(2000);       /* DHT11 needs >= 2 s between samples */
    }
}

/* ------------------------------------------------------------------ */
/*  required by configCHECK_FOR_STACK_OVERFLOW = 2 in FreeRTOSConfig.h */
/*  FreeRTOS >= 10 declares: void vApplicationStackOverflowHook(
 *                               TaskHandle_t xTask, char * pcTaskName );
 * ------------------------------------------------------------------ */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    (void)pcTaskName;
    taskDISABLE_INTERRUPTS();
    for (;;)
    {
    }
}

/* ------------------------------------------------------------------ */
int main(void)
{
    SystemInit();
    USART1_Config();
    LED_GPIO_Init();
    ADC1_Init();                /* ADC1 ch0 on PA0, continuous + DMA */

    xTaskCreate(TaskDisplay, "DISP", 384, NULL, 3, NULL);
    xTaskCreate(TaskLedPB14, "LED14", 128, NULL, 2, NULL);
    xTaskCreate(TaskLedPB15, "LED15", 128, NULL, 1, NULL);

    vTaskStartScheduler();

    for (;;)
    {
    }
}

/* ------------------------------------------------------------------ */
#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
    (void)file;
    (void)line;
    for (;;)
    {
    }
}
#endif

/************************************* END OF FILE ******************************/
