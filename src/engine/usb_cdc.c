#include "usb_cdc.h"

#include <stdio.h>
#include <string.h>

#include "stm32f4xx_gpio.h"
#include "stm32f4xx_rcc.h"

#include "FreeRTOS.h"
#include "task.h"

#include "accel.h"
#include "fw_update.h"
#include "tusb.h"
#include "utils.h"

/* OTG_FS GCCFG. TinyUSB 0.19 forces B-valid in GOTGCTL, but the F407 core
 * (GUID < 0x2000) ignores those bits. NOVBUSSENS makes VBUS appear present
 * without wiring PA9. */
#define USB_OTG_FS_GCCFG (*(volatile uint32_t *)(USB_OTG_FS_PERIPH_BASE + 0x38UL))
#define USB_OTG_FS_GCCFG_VBUSASEN (1UL << 18)
#define USB_OTG_FS_GCCFG_VBUSBSEN (1UL << 19)
#define USB_OTG_FS_GCCFG_NOVBUSSENS (1UL << 21)

uint32_t tusb_time_millis_api(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void usb_otg_fs_force_vbus(void)
{
    uint32_t gccfg = USB_OTG_FS_GCCFG;
    gccfg |= USB_OTG_FS_GCCFG_NOVBUSSENS;
    gccfg &= ~(USB_OTG_FS_GCCFG_VBUSASEN | USB_OTG_FS_GCCFG_VBUSBSEN);
    USB_OTG_FS_GCCFG = gccfg;
}

static void usb_gpio_af(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    GPIO_StructInit(&GPIO_InitStructure);
    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_11 | GPIO_Pin_12;
    GPIO_InitStructure.GPIO_Speed = GPIO_High_Speed;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF;
    GPIO_InitStructure.GPIO_OType = GPIO_OType_PP;
    GPIO_InitStructure.GPIO_PuPd = GPIO_PuPd_NOPULL;
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource11, GPIO_AF_OTG_FS);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource12, GPIO_AF_OTG_FS);
    GPIO_Init(GPIOA, &GPIO_InitStructure);
}

static void usb_force_disconnect(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;

    GPIO_StructInit(&GPIO_InitStructure);
    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_12;
    GPIO_InitStructure.GPIO_Speed = GPIO_High_Speed;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_OUT;
    GPIO_InitStructure.GPIO_OType = GPIO_OType_PP;
    GPIO_InitStructure.GPIO_PuPd = GPIO_PuPd_NOPULL;
    GPIO_Init(GPIOA, &GPIO_InitStructure);
    GPIO_ResetBits(GPIOA, GPIO_Pin_12);
    vTaskDelay(20 / portTICK_PERIOD_MS);
    usb_gpio_af();
}

bool usb_cdc_connected(void)
{
    return tud_cdc_connected();
}

uint32_t usb_cdc_read(void *buf, uint32_t len)
{
    return tud_cdc_read(buf, len);
}

uint32_t usb_cdc_write(void const *buf, uint32_t len)
{
    uint32_t written = tud_cdc_write(buf, len);
    tud_cdc_write_flush();
    return written;
}

void UsbDeviceTask(void *pvParameters)
{
    (void)pvParameters;

    usb_force_disconnect();

    NVIC_SetPriority(OTG_FS_IRQn, 6);

    /* F407 ignores GOTGCTL B-valid override. Mark VBUS present before the
     * stack connects, otherwise the host sees the pull-up and SETUP gets no reply. */
    usb_otg_fs_force_vbus();

    tusb_rhport_init_t dev_init = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL,
    };
    tusb_init(0, &dev_init);

    usb_otg_fs_force_vbus();
    tud_connect();

    while (1)
    {
        tud_task();
        tud_cdc_write_flush();
    }
}

#define USB_CDC_LINE_MAX 128
#define USB_CDC_STATS_MAX 512
#define USB_CDC_TILT_PERIOD_MS 200
#define USB_CDC_CTRL_C 0x03

static char const help_text[] =
    "STM32F4 USB console\r\n"
    "  help   Show this help\r\n"
    "  stats  Print FreeRTOS runtime and heap statistics\r\n"
    "  tilt   Stream pitch and roll every 200 ms; stop with Ctrl+C\r\n"
    "  firmware update  Receive a signed image over YMODEM and reboot\r\n";

void usb_cdc_write_all(void const *buf, uint32_t len)
{
    uint8_t const *data = (uint8_t const *)buf;
    uint32_t sent = 0;

    while (sent < len)
    {
        sent += tud_cdc_write(data + sent, len - sent);
        tud_cdc_write_flush();
        if (sent < len)
        {
            vTaskDelay(1);
        }
    }
}

void usb_cdc_write_str(char const *text)
{
    usb_cdc_write_all(text, (uint32_t)strlen(text));
}

int usb_cdc_read_byte(uint8_t *byte, uint32_t timeout_ms)
{
    return usb_cdc_read_exact(byte, 1, timeout_ms);
}

int usb_cdc_read_exact(void *buf, uint32_t len, uint32_t timeout_ms)
{
    uint8_t *out = (uint8_t *)buf;
    uint32_t got = 0;
    TickType_t start = xTaskGetTickCount();
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);

    while (got < len)
    {
        uint32_t n;

        if (!tud_cdc_connected())
        {
            return -1;
        }
        if ((xTaskGetTickCount() - start) >= timeout)
        {
            return -1;
        }

        n = tud_cdc_available();
        if (n > 0u)
        {
            if (n > (len - got))
            {
                n = len - got;
            }
            got += tud_cdc_read(out + got, n);
        }
        else
        {
            vTaskDelay(1);
        }
    }

    return 0;
}

void usb_cdc_drain_rx(void)
{
    uint8_t buf[64];

    while (tud_cdc_available())
    {
        (void)tud_cdc_read(buf, sizeof(buf));
    }
}

static void usb_cdc_prompt(void)
{
    usb_cdc_write_str("> ");
}

static void usb_cdc_cmd_stats(void)
{
    char stats[USB_CDC_STATS_MAX];

    vTaskGetRunTimeStatistics(stats, sizeof(stats));
    usb_cdc_write_str(stats);

    heap_stats_format(stats, sizeof(stats));
    usb_cdc_write_str(stats);
    usb_cdc_write_str("\r\n");
}

static bool usb_cdc_read_ctrl_c(void)
{
    bool stop = false;

    while (tud_cdc_available())
    {
        uint8_t buf[64];
        uint32_t count = tud_cdc_read(buf, sizeof(buf));

        for (uint32_t i = 0; i < count; i++)
        {
            if (buf[i] == USB_CDC_CTRL_C)
            {
                stop = true;
            }
        }
    }

    return stop;
}

static void usb_cdc_cmd_tilt(void)
{
    TickType_t last_wake = xTaskGetTickCount();

    usb_cdc_write_str("tilt: streaming every 200 ms, Ctrl+C to stop\r\n");

    while (tud_cdc_connected())
    {
        float pitch_deg;
        float roll_deg;
        char line[48];

        if (usb_cdc_read_ctrl_c())
        {
            usb_cdc_write_str("^C\r\n");
            return;
        }

        if (accel_get_tilt(&pitch_deg, &roll_deg))
        {
            snprintf(line, sizeof(line), "pitch=%d roll=%d\r\n", (int)pitch_deg, (int)roll_deg);
            usb_cdc_write_str(line);
        }
        else
        {
            usb_cdc_write_str("tilt unavailable\r\n");
        }

        last_wake += USB_CDC_TILT_PERIOD_MS / portTICK_PERIOD_MS;
        while (tud_cdc_connected() && (int32_t)(last_wake - xTaskGetTickCount()) > 0)
        {
            if (usb_cdc_read_ctrl_c())
            {
                usb_cdc_write_str("^C\r\n");
                return;
            }
            vTaskDelay(1);
        }
    }
}

static void usb_cdc_run_command(char *line)
{
    if (line[0] == '\0')
    {
        return;
    }

    if (strcmp(line, "help") == 0)
    {
        usb_cdc_write_str(help_text);
    }
    else if (strcmp(line, "stats") == 0)
    {
        usb_cdc_cmd_stats();
    }
    else if (strcmp(line, "tilt") == 0)
    {
        usb_cdc_cmd_tilt();
    }
    else if (strcmp(line, "firmware update") == 0)
    {
        fw_update_run();
    }
    else
    {
        usb_cdc_write_str("Unknown command. Type help.\r\n");
    }
}

void UsbCdcTask(void *pvParameters)
{
    (void)pvParameters;
    bool banner_sent = false;
    char line[USB_CDC_LINE_MAX + 1];
    uint32_t line_len = 0;
    bool skip_lf = false;

    while (1)
    {
        if (!tud_cdc_connected())
        {
            banner_sent = false;
            line_len = 0;
            skip_lf = false;
            vTaskDelay(1);
            continue;
        }

        if (!banner_sent)
        {
            usb_cdc_write_str("USB CDC ready\r\n");
            usb_cdc_prompt();
            banner_sent = true;
        }

        while (tud_cdc_available())
        {
            uint8_t buf[64];
            uint32_t count = tud_cdc_read(buf, sizeof(buf));

            for (uint32_t i = 0; i < count; i++)
            {
                uint8_t c = buf[i];

                if (skip_lf && c == '\n')
                {
                    skip_lf = false;
                    continue;
                }
                skip_lf = false;

                if (c == USB_CDC_CTRL_C)
                {
                    line_len = 0;
                    usb_cdc_write_str("^C\r\n");
                    usb_cdc_prompt();
                }
                else if (c == '\r' || c == '\n')
                {
                    line[line_len] = '\0';
                    usb_cdc_write_str("\r\n");
                    usb_cdc_run_command(line);
                    line_len = 0;
                    skip_lf = (c == '\r');
                    if (tud_cdc_connected())
                    {
                        usb_cdc_prompt();
                    }
                }
                else if (c == 0x08 || c == 0x7F)
                {
                    if (line_len > 0)
                    {
                        line_len--;
                        usb_cdc_write_str("\b \b");
                    }
                }
                else if (c >= 0x20 && line_len < USB_CDC_LINE_MAX)
                {
                    line[line_len++] = (char)c;
                    usb_cdc_write_all(&c, 1);
                }
            }
        }

        vTaskDelay(1);
    }
}
