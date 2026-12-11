/**
  ******************************************************************************
  * @file    oled_i2c.c
  * @brief   Software I2C master for the 0.96" SSD1306 OLED (HS96L03W2C03)
  *
  * Time base: DWT->CYCCNT, same idea as dht11.c. SysTick belongs to FreeRTOS,
  * so no other timer is touched. DWT is enabled here too (idempotent), so this
  * driver works even if DHT11_Init() was never called.
  ******************************************************************************
  */
#include "oled_i2c.h"

#define OLED_DEMCR          (*(volatile uint32_t *)0xE000EDFC)
#define OLED_DWT_CTRL       (*(volatile uint32_t *)0xE0001000)
#define OLED_DWT_CYCCNT     (*(volatile uint32_t *)0xE0001004)
#define OLED_DEMCR_TRCENA   (1UL << 24)
#define OLED_DWT_CYCCNTENA  (1UL << 0)

/* system_stm32f10x.h of this old CMSIS does not export SystemCoreClock */
#define OLED_CPU_HZ         72000000UL
#define OLED_CYC_PER_US     (OLED_CPU_HZ / 1000000UL)

static uint8_t s_dwt_ok = 0;
static uint8_t s_addr   = OLED_I2C_ADDR;    /* 8-bit write address, 0x78 or 0x7A */
static uint16_t s_scl   = OLED_SCL_PIN;     /* runtime, so SCL/SDA can be swapped */
static uint16_t s_sda   = OLED_SDA_PIN;

/* ------------------------------------------------------------------ */
/*  microsecond delay                                                  */
/* ------------------------------------------------------------------ */
static void oled_delay_us(uint32_t us)
{
    volatile uint32_t i;

    if (!s_dwt_ok)
    {
        /* very rough fallback, only used if DWT is unavailable */
        while (us--)
        {
            for (i = 0; i < 18; i++)
            {
            }
        }
        return;
    }

    {
        uint32_t start = OLED_DWT_CYCCNT;
        uint32_t ticks = us * OLED_CYC_PER_US;

        while ((OLED_DWT_CYCCNT - start) < ticks)
        {
        }
    }
}

/* ------------------------------------------------------------------ */
/*  pin helpers: release = input pull-up, drive low = open drain       */
/*  On STM32F1 an input pin with CNF=10 uses ODR as pull-up/pull-down  */
/*  select, so ODR must be 1 before switching to IPU.                  */
/* ------------------------------------------------------------------ */
static void oled_pin_od(GPIO_TypeDef *port, uint16_t pin)
{
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = pin;
    g.GPIO_Mode  = GPIO_Mode_Out_OD;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(port, &g);
}

static void oled_pin_ipu(GPIO_TypeDef *port, uint16_t pin)
{
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = pin;
    g.GPIO_Mode  = GPIO_Mode_IPU;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(port, &g);
}

#define SCL_HIGH()  do { GPIO_SetBits(OLED_SCL_PORT, s_scl);   oled_pin_ipu(OLED_SCL_PORT, s_scl); } while (0)
#define SCL_LOW()   do { GPIO_ResetBits(OLED_SCL_PORT, s_scl);  oled_pin_od(OLED_SCL_PORT, s_scl);  } while (0)
#define SDA_HIGH()  do { GPIO_SetBits(OLED_SDA_PORT, s_sda);   oled_pin_ipu(OLED_SDA_PORT, s_sda); } while (0)
#define SDA_LOW()   do { GPIO_ResetBits(OLED_SDA_PORT, s_sda);  oled_pin_od(OLED_SDA_PORT, s_sda);  } while (0)
#define SDA_READ()  ((OLED_SDA_PORT->IDR & s_sda) ? 1 : 0)

#define I2C_DLY()   oled_delay_us(OLED_I2C_DELAY_US)

/* ------------------------------------------------------------------ */
/*  bus primitives                                                     */
/* ------------------------------------------------------------------ */
static void i2c_start(void)
{
    SDA_HIGH();
    I2C_DLY();
    SCL_HIGH();
    I2C_DLY();
    SDA_LOW();          /* SDA falls while SCL is high */
    I2C_DLY();
    SCL_LOW();
    I2C_DLY();
}

static void i2c_stop(void)
{
    SDA_LOW();
    I2C_DLY();
    SCL_HIGH();
    I2C_DLY();
    SDA_HIGH();         /* SDA rises while SCL is high */
    I2C_DLY();
}

/* returns 0 = ACK received, 1 = NACK */
static uint8_t i2c_write_byte(uint8_t dat)
{
    uint8_t i;
    uint8_t nack;

    for (i = 0; i < 8; i++)
    {
        if (dat & 0x80)
        {
            SDA_HIGH();
        }
        else
        {
            SDA_LOW();
        }
        I2C_DLY();
        SCL_HIGH();
        I2C_DLY();
        SCL_LOW();
        I2C_DLY();
        dat <<= 1;
    }

    /* 9th clock: release SDA and read the slave's ACK */
    SDA_HIGH();
    I2C_DLY();
    SCL_HIGH();
    I2C_DLY();
    nack = (uint8_t)SDA_READ();     /* 0 = ACK */
    SCL_LOW();
    I2C_DLY();

    return nack;
}

/* If a previous master was reset in the middle of a transfer, the slave may
 * hold SDA low forever. Clock 9 times and issue a STOP to free the bus. */
static void i2c_bus_recover(void)
{
    uint8_t i;

    SDA_HIGH();
    I2C_DLY();
    for (i = 0; i < 9; i++)
    {
        SCL_LOW();
        I2C_DLY();
        SCL_HIGH();
        I2C_DLY();
    }
    i2c_stop();
}

/* ------------------------------------------------------------------ */
/*  public API                                                         */
/* ------------------------------------------------------------------ */
uint8_t OLED_I2C_Init(void)
{
    uint32_t a;
    uint32_t i;

    RCC_APB2PeriphClockCmd(OLED_GPIO_CLK, ENABLE);

    /* enable DWT cycle counter (safe to call after dht11.c did the same) */
    OLED_DEMCR     |= OLED_DEMCR_TRCENA;
    OLED_DWT_CYCCNT = 0;
    OLED_DWT_CTRL  |= OLED_DWT_CYCCNTENA;

    a = OLED_DWT_CYCCNT;
    for (i = 0; i < 1000; i++)
    {
    }
    s_dwt_ok = (OLED_DWT_CYCCNT != a) ? 1 : 0;

    SDA_HIGH();
    SCL_HIGH();

    /* SDA stuck low means the slave is mid-byte: recover the bus */
    if (!SDA_READ())
    {
        i2c_bus_recover();
    }

    return 0;
}

void OLED_DelayMs(uint32_t ms)
{
    while (ms--)
    {
        oled_delay_us(1000);
    }
}

uint8_t OLED_I2C_SetAddr(uint8_t a)
{
    s_addr = a;
    return OLED_I2C_Probe(a);
}

uint8_t OLED_I2C_GetAddr(void)
{
    return s_addr;
}

/* both lines as inputs with pull-up, report their idle level */
void OLED_I2C_ReadLines(uint8_t *scl, uint8_t *sda)
{
    SDA_HIGH();
    SCL_HIGH();
    oled_delay_us(5);
    *scl = (OLED_SCL_PORT->IDR & s_scl) ? 1 : 0;
    *sda = (OLED_SDA_PORT->IDR & s_sda) ? 1 : 0;
}

/* move the bus to another pin pair (used to survive a swapped cable) */
void OLED_I2C_UsePins(uint16_t scl_pin, uint16_t sda_pin)
{
    s_scl = scl_pin;
    s_sda = sda_pin;
    SDA_HIGH();
    SCL_HIGH();
    i2c_bus_recover();
}

/* Try the cable in both orientations and both common slave addresses.
 * Returns 0 on success, 1 if nothing answered. */
uint8_t OLED_I2C_Autodetect(uint8_t *addr, uint8_t *swapped)
{
    uint8_t pass;
    uint8_t a;

    for (pass = 0; pass < 2; pass++)
    {
        if (pass == 0)
        {
            OLED_I2C_UsePins(OLED_SCL_PIN, OLED_SDA_PIN);
        }
        else
        {
            OLED_I2C_UsePins(OLED_SDA_PIN, OLED_SCL_PIN);
        }

        for (a = 0; a < 2; a++)
        {
            uint8_t w = (a == 0) ? OLED_I2C_ADDR : (uint8_t)(OLED_I2C_ADDR + 2);

            if (OLED_I2C_Probe(w) == 0)
            {
                s_addr    = w;
                *addr     = w;
                *swapped  = pass;
                return 0;
            }
        }
    }

    *addr    = 0;
    *swapped = 0;
    return 1;
}

uint8_t OLED_I2C_Probe(uint8_t a)
{
    uint8_t nack;

    i2c_start();
    nack = i2c_write_byte(a);
    i2c_stop();

    return nack;        /* 0 = ACK */
}

uint8_t OLED_I2C_Write(uint8_t ctrl, const uint8_t *buf, uint16_t len)
{
    uint16_t i;

    i2c_start();
    if (i2c_write_byte(s_addr))         { i2c_stop(); return 1; }   /* no ACK */
    if (i2c_write_byte(ctrl))           { i2c_stop(); return 2; }   /* no ACK */
    for (i = 0; i < len; i++)
    {
        if (i2c_write_byte(buf[i]))      { i2c_stop(); return 3; }  /* no ACK */
    }
    i2c_stop();
    return 0;
}

uint8_t OLED_I2C_WriteByte(uint8_t ctrl, uint8_t dat)
{
    return OLED_I2C_Write(ctrl, &dat, 1);
}
