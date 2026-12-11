#ifndef __DHT11_H
#define __DHT11_H

#include "stm32f10x.h"

/* ===================== 用户配置区 =====================
 * DHT11 的 DATA 脚接在哪个 GPIO，只改下面三行。
 * 当前配置：PB5  ——  对应工控板 J7 排针第 8 脚。
 */
#define DHT11_GPIO_CLK      RCC_APB2Periph_GPIOB
#define DHT11_GPIO_PORT     GPIOB
#define DHT11_GPIO_PIN      GPIO_Pin_5

/* ===================== 返回码 ===================== */
#define DHT11_OK            0   /* 读取成功 */
#define DHT11_ERR_NO_RESP   1   /* 从机没有应答：接线/供电/引脚配错/上电未满 1s */
#define DHT11_ERR_TIMEOUT   2   /* 读到一半超时：时序被打断或线太长 */
#define DHT11_ERR_CHECKSUM  3   /* 校验和不匹配，本次数据不可信（应重读） */
#define DHT11_ERR_NO_DWT    4   /* 内核 DWT 周期计数器不可用（初始化失败） */

/* ===================== 数据结构 ===================== */
typedef struct
{
    uint8_t humi_int;    /* 湿度整数部分，单位 %RH */
    uint8_t humi_dec;    /* 湿度小数部分，DHT11 恒为 0 */
    uint8_t temp_int;    /* 温度整数部分，单位 ℃（负温时为绝对值） */
    uint8_t temp_dec;    /* 温度小数部分，bit7 = 1 表示负温度 */
    uint8_t check_sum;   /* 校验和 */
} DHT11_Data_TypeDef;

/* 初始化：配置 GPIO + 打开 DWT 微秒时基。返回 DHT11_OK 表示成功 */
uint8_t DHT11_Init(void);

/* 读一次温湿度（内部含 20ms 起始信号，会占用约 25ms）。
 * 返回 DHT11_OK 表示 data 有效，其它值见上面的返回码。
 * 注意：两次调用间隔必须 > 2s。 */
uint8_t DHT11_Read(DHT11_Data_TypeDef *data);

/* 最近一次读到的 5 个原始字节（调试用：即使校验失败也能看到收到了什么） */
extern uint8_t DHT11_RawBuf[5];

#endif /* __DHT11_H */
