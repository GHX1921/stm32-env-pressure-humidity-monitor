/**
  ******************************************************************************
  * @file    dht11.c
  * @brief   DHT11 温湿度传感器驱动（单总线），适配 STM32F103 + FreeRTOS
  *
  * 时基说明：
  *   本工程 FreeRTOS 已把 SysTick 用作系统节拍（FreeRTOSConfig.h 里
  *   #define xPortSysTickHandler SysTick_Handler），所以 SysTick.c 里的
  *   Delay_us 既不能编进工程、也不能再用。这里改用 Cortex-M3 内核自带的
  *   DWT 周期计数器（CYCCNT）做微秒延时：不复用任何外设、不受中断影响、
  *   精度 1/72us，野火官方例程 core_delay.c 用的也是同一套机制。
  *
  * 时序（DHT11 数据手册 v1.3 / 野火模块手册）：
  *   起始：主机拉低 18~30ms（典型 20ms）
  *   响应：从机 83us 低 + 87us 高
  *   数据：40bit，高位先出；每 bit 54us 低 + 高电平
  *         高 23~27us = 0，高 68~74us = 1
  *         8bit 湿度整数 + 8bit 湿度小数 + 8bit 温度整数 + 8bit 温度小数 + 8bit 校验
  ******************************************************************************
  */

#include "dht11.h"
#include "FreeRTOS.h"
#include "task.h"

/* ---------- DWT 周期计数器（CMSIS 1.30 的 core_cm3.h 未定义 DWT 结构体） ---------- */
#define DHT11_DEMCR          (*(volatile uint32_t *)0xE000EDFC)  /* CoreDebug->DEMCR */
#define DHT11_DWT_CTRL       (*(volatile uint32_t *)0xE0001000)  /* DWT->CTRL       */
#define DHT11_DWT_CYCCNT     (*(volatile uint32_t *)0xE0001004)  /* DWT->CYCCNT     */
#define DHT11_DEMCR_TRCENA   (1UL << 24)
#define DHT11_DWT_CYCCNTENA  (1UL << 0)

/* 本工程主频 72MHz（system_stm32f10x.c 里 SetSysClockTo72）。
 * 注意：这套 CMSIS 1.30 的 system_stm32f10x.h 只声明了 SystemInit，
 *       没有导出 SystemCoreClock 变量，所以这里不能用它，直接写常量。 */
#define DHT11_CPU_HZ         72000000UL
#define DHT11_CYC_PER_US     (DHT11_CPU_HZ / 1000000UL)

/* ---------- 引脚操作 ---------- */
#define DHT11_DATA_IN()     ((DHT11_GPIO_PORT->IDR & DHT11_GPIO_PIN) ? 1 : 0)

#define DHT11_LOW()         GPIO_ResetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN)
#define DHT11_HIGH()        GPIO_SetBits(DHT11_GPIO_PORT, DHT11_GPIO_PIN)

/* 切成推挽输出：主机主动拉低 / 拉高总线 */
#define DHT11_PIN_OUT()                                                    \
    do {                                                                   \
        GPIO_InitTypeDef gpio;                                             \
        gpio.GPIO_Pin   = DHT11_GPIO_PIN;                                  \
        gpio.GPIO_Mode  = GPIO_Mode_Out_PP;                                \
        gpio.GPIO_Speed = GPIO_Speed_50MHz;                                \
        GPIO_Init(DHT11_GPIO_PORT, &gpio);                                 \
    } while (0)

/* 切成上拉输入：释放总线，由模块上的上拉电阻把线拉高 */
#define DHT11_PIN_IN()                                                     \
    do {                                                                   \
        GPIO_InitTypeDef gpio;                                             \
        gpio.GPIO_Pin   = DHT11_GPIO_PIN;                                  \
        gpio.GPIO_Mode  = GPIO_Mode_IPU;                                   \
        gpio.GPIO_Speed = GPIO_Speed_50MHz;                                \
        GPIO_Init(DHT11_GPIO_PORT, &gpio);                                 \
    } while (0)

/* DWT 是否可用：不可用时 DHT11_Read 直接返回错误，避免死等 */
static uint8_t s_dwt_ready = 0;

/* 最近一次读到的原始 5 字节（调试用：即使校验失败也能看到收到了什么） */
uint8_t DHT11_RawBuf[5] = {0, 0, 0, 0, 0};

/* ---------- 微秒级延时 / 电平等待 ---------- */
static void dht11_delay_us(uint32_t us)
{
    uint32_t start = DHT11_DWT_CYCCNT;
    uint32_t ticks = us * DHT11_CYC_PER_US;

    while ((DHT11_DWT_CYCCNT - start) < ticks)
    {
    }
}

/* 等待总线电平变成 level（0/1），超时返回 1。
 * 注意语义：这是"等到 level"，不是"等到 != level"。
 * 判总线状态必须用"等到某个电平"，否则总线本来就在目标电平时会立刻返回，
 * 整个 40bit 会整体错一位。 */
static uint8_t dht11_wait_until(uint8_t level, uint32_t timeout_us)
{
    uint32_t start = DHT11_DWT_CYCCNT;
    uint32_t limit = timeout_us * DHT11_CYC_PER_US;

    while (DHT11_DATA_IN() != level)
    {
        if ((DHT11_DWT_CYCCNT - start) > limit)
        {
            return 1;
        }
    }
    return 0;
}

/* ---------- 对外接口 ---------- */
uint8_t DHT11_Init(void)
{
    GPIO_InitTypeDef gpio;
    uint32_t         a;
    uint32_t         i;

    RCC_APB2PeriphClockCmd(DHT11_GPIO_CLK, ENABLE);

    gpio.GPIO_Pin   = DHT11_GPIO_PIN;
    gpio.GPIO_Mode  = GPIO_Mode_IPU;      /* 空闲状态：上拉输入，总线由模块拉高 */
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(DHT11_GPIO_PORT, &gpio);

    /* 打开 DWT 周期计数器作为微秒时基 */
    DHT11_DEMCR      |= DHT11_DEMCR_TRCENA;
    DHT11_DWT_CYCCNT  = 0;
    DHT11_DWT_CTRL   |= DHT11_DWT_CYCCNTENA;

    /* 自检：CYCCNT 必须能计数，否则 dht11_delay_us 会死等 */
    a = DHT11_DWT_CYCCNT;
    for (i = 0; i < 1000; i++)
    {
    }
    if (DHT11_DWT_CYCCNT == a)
    {
        s_dwt_ready = 0;
        return DHT11_ERR_NO_DWT;
    }

    s_dwt_ready = 1;
    return DHT11_OK;
}

uint8_t DHT11_Read(DHT11_Data_TypeDef *data)
{
    uint8_t buf[5];
    uint8_t i;
    uint8_t j;
    uint8_t err = 0;

    /* DWT 时基不可用时直接返回，否则 dht11_delay_us() 会死等 */
    if (!s_dwt_ready)
    {
        return DHT11_ERR_NO_DWT;
    }

    /* ---------- 1. 起始信号：拉低 20ms（手册 18~30ms） ---------- */
    DHT11_PIN_OUT();
    DHT11_LOW();
    vTaskDelay(pdMS_TO_TICKS(20));

    /* ---------- 2. 释放总线，进入临界区读 40bit ----------
     * 临界区约 5ms：防止 FreeRTOS 的 SysTick（1ms 一次）打断 40us 采样点。
     * 代价是每次读取会丢掉几个 tick，对 2s 的采样周期没有影响。
     */
    taskENTER_CRITICAL();

    DHT11_PIN_IN();                 /* 释放总线，上拉电阻把线拉高 */

    /* 响应信号：从机把线拉低 83us，再拉高 87us，然后才是第 1 个 bit */
    if (dht11_wait_until(0, 100))       /* 等从机响应：线变低（最长约 40us） */
    {
        err = DHT11_ERR_NO_RESP;
    }
    else if (dht11_wait_until(1, 100))  /* 等 83us 响应低电平结束：线变高 */
    {
        err = DHT11_ERR_TIMEOUT;
    }
    else if (dht11_wait_until(0, 100))  /* 等 87us 响应高电平结束：线变低 */
    {
        err = DHT11_ERR_TIMEOUT;
    }

    /* ---------- 3. 连续读 40bit ---------- */
    if (!err)
    {
        for (i = 0; (i < 5) && (!err); i++)
        {
            buf[i] = 0;
            for (j = 0; j < 8; j++)
            {
                /* 每 bit 先有 54us 低电平，等它结束（线变高） */
                if (dht11_wait_until(1, 100))
                {
                    err = DHT11_ERR_TIMEOUT;
                    break;
                }

                /* 40us 后采样：0 的高电平 27us 左右已结束（读到低），
                 * 1 的高电平 70us 左右还没结束（读到高） */
                dht11_delay_us(40);

                if (DHT11_DATA_IN())
                {
                    buf[i] |= (uint8_t)(1 << (7 - j));      /* 高位先出 */
                    if (dht11_wait_until(0, 100))           /* 等这个 1 的高电平结束 */
                    {
                        err = DHT11_ERR_TIMEOUT;
                        break;
                    }
                }
            }
        }
    }

    taskEXIT_CRITICAL();

    /* 读完保持输入状态：模块送完最后 54us 低电平后会释放总线，
     * 这里不推挽输出高，避免和从机的低电平对顶。 */
    if (err)
    {
        return err;
    }

    for (i = 0; i < 5; i++)
    {
        DHT11_RawBuf[i] = buf[i];
    }

    data->humi_int  = buf[0];
    data->humi_dec  = buf[1];
    data->temp_int  = buf[2];
    data->temp_dec  = buf[3];
    data->check_sum = buf[4];

    if ((uint8_t)(buf[0] + buf[1] + buf[2] + buf[3]) != buf[4])
    {
        return DHT11_ERR_CHECKSUM;
    }

    return DHT11_OK;
}

/************************************* END OF FILE ******************************/
