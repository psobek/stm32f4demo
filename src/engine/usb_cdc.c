#include "usb_cdc.h"

#include "stm32f4xx_gpio.h"
#include "stm32f4xx_rcc.h"

#include "FreeRTOS.h"
#include "task.h"

#include "tusb.h"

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

static void usb_cdc_write_all(uint8_t const *data, uint32_t len)
{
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

void UsbCdcTask(void *pvParameters)
{
    (void)pvParameters;
    bool banner_sent = false;
    uint8_t line[USB_CDC_LINE_MAX];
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
            static char const banner[] = "USB CDC ready\r\n";
            tud_cdc_write(banner, sizeof(banner) - 1);
            tud_cdc_write_flush();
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

                if (c == '\r' || c == '\n')
                {
                    usb_cdc_write_all(line, line_len);
                    usb_cdc_write_all((uint8_t const *)"\r\n", 2);
                    line_len = 0;
                    skip_lf = (c == '\r');
                }
                else if (line_len < USB_CDC_LINE_MAX)
                {
                    line[line_len++] = c;
                }
            }
        }

        vTaskDelay(1);
    }
}
