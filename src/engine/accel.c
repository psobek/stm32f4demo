#include "accel.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>

#include "stm32f4xx_gpio.h"
#include "stm32f4xx_spi.h"

#include "FreeRTOS.h"
#include "task.h"

#include "utils.h"

#define ACCEL_SPI_TIMEOUT 100000u
#define ACCEL_CS_PIN GPIO_Pin_3

#define ACCEL_READ 0x80u
#define ACCEL_AUTO_INC 0x40u

#define ACCEL_WHO_AM_I_REG 0x0Fu
#define LIS302DL_WHO_AM_I 0x3Bu
#define LIS3DSH_WHO_AM_I 0x3Fu

#define LIS302DL_CTRL_REG1 0x20u
#define LIS302DL_OUT_X 0x29u
#define LIS302DL_CTRL_REG1_CFG 0x47u /* 100 Hz, active, +/-2.3 g, XYZ */
#define LIS302DL_SENS_G 0.018f

#define LIS3DSH_CTRL_REG4 0x20u
#define LIS3DSH_CTRL_REG5 0x24u
#define LIS3DSH_OUT_X_L 0x28u
#define LIS3DSH_CTRL_REG4_CFG 0x6Fu /* 100 Hz, BDU, XYZ */
#define LIS3DSH_CTRL_REG5_CFG 0x00u /* +/-2 g */
#define LIS3DSH_SENS_G 0.00006f

#define ACCEL_FILTER_ALPHA 0.15f
#define ACCEL_RAD_TO_DEG 57.2957795f
#define ACCEL_SAMPLE_PERIOD_MS 20
#define ACCEL_LOG_PERIOD_SAMPLES 10

typedef enum
{
    ACCEL_CHIP_NONE = 0,
    ACCEL_CHIP_LIS302DL,
    ACCEL_CHIP_LIS3DSH
} accel_chip_t;

typedef struct
{
    float ax;
    float ay;
    float az;
    float pitch_deg;
    float roll_deg;
    bool valid;
} accel_state_t;

static accel_chip_t accel_chip = ACCEL_CHIP_NONE;
static uint8_t accel_id = 0;
static accel_state_t accel_state;
static float filt_ax;
static float filt_ay;
static float filt_az;
static bool filter_primed;

/* newlib nano libm sqrtf still references __errno. */
int *__errno(void)
{
    static int accel_errno;
    return &accel_errno;
}

static void accel_cs_low(void)
{
    GPIO_ResetBits(GPIOE, ACCEL_CS_PIN);
}

static void accel_cs_high(void)
{
    GPIO_SetBits(GPIOE, ACCEL_CS_PIN);
}

static bool spi_wait_flag(uint16_t flag, FlagStatus status)
{
    uint32_t timeout = ACCEL_SPI_TIMEOUT;

    while (SPI_I2S_GetFlagStatus(SPI1, flag) != status)
    {
        if ((timeout--) == 0)
        {
            return false;
        }
    }
    return true;
}

static bool spi_xfer(uint8_t tx, uint8_t *rx)
{
    if (!spi_wait_flag(SPI_I2S_FLAG_TXE, SET))
    {
        return false;
    }
    SPI_I2S_SendData(SPI1, tx);
    if (!spi_wait_flag(SPI_I2S_FLAG_RXNE, SET))
    {
        return false;
    }
    *rx = (uint8_t)SPI_I2S_ReceiveData(SPI1);
    return true;
}

static bool accel_write_reg(uint8_t reg, uint8_t value)
{
    uint8_t dummy;

    accel_cs_low();
    if (!spi_xfer(reg, &dummy) || !spi_xfer(value, &dummy) ||
        !spi_wait_flag(SPI_I2S_FLAG_BSY, RESET))
    {
        accel_cs_high();
        return false;
    }
    accel_cs_high();
    return true;
}

static bool accel_read_reg(uint8_t reg, uint8_t *value)
{
    uint8_t dummy;

    accel_cs_low();
    if (!spi_xfer((uint8_t)(reg | ACCEL_READ), &dummy) || !spi_xfer(0x00, value) ||
        !spi_wait_flag(SPI_I2S_FLAG_BSY, RESET))
    {
        accel_cs_high();
        return false;
    }
    accel_cs_high();
    return true;
}

static bool accel_read_burst(uint8_t reg, uint8_t *buf, uint8_t len)
{
    uint8_t dummy;
    uint8_t i;

    accel_cs_low();
    if (!spi_xfer((uint8_t)(reg | ACCEL_READ | ACCEL_AUTO_INC), &dummy))
    {
        accel_cs_high();
        return false;
    }
    for (i = 0; i < len; i++)
    {
        if (!spi_xfer(0x00, &buf[i]))
        {
            accel_cs_high();
            return false;
        }
    }
    if (!spi_wait_flag(SPI_I2S_FLAG_BSY, RESET))
    {
        accel_cs_high();
        return false;
    }
    accel_cs_high();
    return true;
}

static bool accel_read_g(float *ax, float *ay, float *az)
{
    uint8_t buf[6];

    if (accel_chip == ACCEL_CHIP_LIS302DL)
    {
        /* OUT_X/Y/Z sit on odd addresses 0x29, 0x2B, 0x2D. */
        if (!accel_read_burst(LIS302DL_OUT_X, buf, 5))
        {
            return false;
        }
        *ax = (float)(int8_t)buf[0] * LIS302DL_SENS_G;
        *ay = (float)(int8_t)buf[2] * LIS302DL_SENS_G;
        *az = (float)(int8_t)buf[4] * LIS302DL_SENS_G;
        return true;
    }

    if (accel_chip == ACCEL_CHIP_LIS3DSH)
    {
        int16_t raw_x;
        int16_t raw_y;
        int16_t raw_z;

        if (!accel_read_burst(LIS3DSH_OUT_X_L, buf, 6))
        {
            return false;
        }
        raw_x = (int16_t)((uint16_t)buf[1] << 8 | buf[0]);
        raw_y = (int16_t)((uint16_t)buf[3] << 8 | buf[2]);
        raw_z = (int16_t)((uint16_t)buf[5] << 8 | buf[4]);
        *ax = (float)raw_x * LIS3DSH_SENS_G;
        *ay = (float)raw_y * LIS3DSH_SENS_G;
        *az = (float)raw_z * LIS3DSH_SENS_G;
        return true;
    }

    return false;
}

static void accel_store_state(float ax, float ay, float az, float pitch_deg, float roll_deg)
{
    taskENTER_CRITICAL();
    accel_state.ax = ax;
    accel_state.ay = ay;
    accel_state.az = az;
    accel_state.pitch_deg = pitch_deg;
    accel_state.roll_deg = roll_deg;
    accel_state.valid = true;
    taskEXIT_CRITICAL();
}

bool accel_init(void)
{
    uint8_t id = 0;

    accel_chip = ACCEL_CHIP_NONE;
    accel_id = 0;
    filter_primed = false;
    accel_state.valid = false;

    if (!accel_read_reg(ACCEL_WHO_AM_I_REG, &id))
    {
        debug("Accel SPI read failed");
        return false;
    }

    accel_id = id;
    debug("Accel WHO_AM_I:");
    debughex(id);

    if (id == LIS302DL_WHO_AM_I)
    {
        if (!accel_write_reg(LIS302DL_CTRL_REG1, LIS302DL_CTRL_REG1_CFG))
        {
            debug("LIS302DL config failed");
            return false;
        }
        accel_chip = ACCEL_CHIP_LIS302DL;
        debug("Accel LIS302DL");
        return true;
    }

    if (id == LIS3DSH_WHO_AM_I)
    {
        if (!accel_write_reg(LIS3DSH_CTRL_REG5, LIS3DSH_CTRL_REG5_CFG) ||
            !accel_write_reg(LIS3DSH_CTRL_REG4, LIS3DSH_CTRL_REG4_CFG))
        {
            debug("LIS3DSH config failed");
            return false;
        }
        accel_chip = ACCEL_CHIP_LIS3DSH;
        debug("Accel LIS3DSH");
        return true;
    }

    debug("Accel unknown chip");
    return false;
}

bool accel_sample(void)
{
    float ax;
    float ay;
    float az;
    float pitch_deg;
    float roll_deg;
    float horiz;

    if (!accel_read_g(&ax, &ay, &az))
    {
        return false;
    }

    if (!filter_primed)
    {
        filt_ax = ax;
        filt_ay = ay;
        filt_az = az;
        filter_primed = true;
    }
    else
    {
        filt_ax += ACCEL_FILTER_ALPHA * (ax - filt_ax);
        filt_ay += ACCEL_FILTER_ALPHA * (ay - filt_ay);
        filt_az += ACCEL_FILTER_ALPHA * (az - filt_az);
    }

    horiz = sqrtf(filt_ay * filt_ay + filt_az * filt_az);
    roll_deg = atan2f(filt_ay, filt_az) * ACCEL_RAD_TO_DEG;
    pitch_deg = atan2f(-filt_ax, horiz) * ACCEL_RAD_TO_DEG;
    accel_store_state(filt_ax, filt_ay, filt_az, pitch_deg, roll_deg);
    return true;
}

bool accel_get_tilt(float *pitch_deg, float *roll_deg)
{
    bool valid;

    taskENTER_CRITICAL();
    valid = accel_state.valid;
    if (valid)
    {
        if (pitch_deg != NULL)
        {
            *pitch_deg = accel_state.pitch_deg;
        }
        if (roll_deg != NULL)
        {
            *roll_deg = accel_state.roll_deg;
        }
    }
    taskEXIT_CRITICAL();
    return valid;
}

bool accel_get_g(float *ax, float *ay, float *az)
{
    bool valid;

    taskENTER_CRITICAL();
    valid = accel_state.valid;
    if (valid)
    {
        if (ax != NULL)
        {
            *ax = accel_state.ax;
        }
        if (ay != NULL)
        {
            *ay = accel_state.ay;
        }
        if (az != NULL)
        {
            *az = accel_state.az;
        }
    }
    taskEXIT_CRITICAL();
    return valid;
}

uint8_t accel_who_am_i(void)
{
    return accel_id;
}

void AccelTask(void *pvParameters)
{
    TickType_t last_wake;
    uint32_t samples = 0;
    char buf[48];

    (void)pvParameters;

    if (!accel_init())
    {
        while (1)
        {
            vTaskDelay(1000 / portTICK_PERIOD_MS);
        }
    }

    vTaskDelay(10 / portTICK_PERIOD_MS);
    last_wake = xTaskGetTickCount();
    while (1)
    {
        vTaskDelayUntil(&last_wake, ACCEL_SAMPLE_PERIOD_MS / portTICK_PERIOD_MS);
        if (!accel_sample())
        {
            debug("Accel sample failed");
            continue;
        }

        samples++;
        if ((samples % ACCEL_LOG_PERIOD_SAMPLES) == 0)
        {
            float pitch_deg;
            float roll_deg;

            if (accel_get_tilt(&pitch_deg, &roll_deg))
            {
                snprintf(buf, sizeof(buf), "pitch=%d roll=%d", (int)pitch_deg, (int)roll_deg);
                debug(buf);
            }
        }
    }
}
