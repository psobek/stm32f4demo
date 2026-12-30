#include "fw_update.h"

#include <stdio.h>
#include <string.h>

#include "bootutil/bootutil_public.h"
#include "bootutil/image.h"
#include "flash_layout.h"
#include "flash_map_backend/flash_map_backend.h"
#include "sysflash/sysflash.h"
#include "usb_cdc.h"
#include "ymodem.h"

#include "stm32f4xx.h"

#include "FreeRTOS.h"
#include "task.h"

#define FW_UPDATE_MAX_SIZE SLOT0_SIZE
#define FW_UPDATE_WRITE_ALIGN 8u

static uint8_t write_tail[FW_UPDATE_WRITE_ALIGN];
static uint32_t write_tail_len;
static uint32_t write_base;

static int fw_flash_write_aligned(uint32_t offset, const uint8_t *data, uint32_t len)
{
    const struct flash_area *fa = 0;

    if (flash_area_open(FLASH_AREA_IMAGE_SECONDARY_0, &fa) != 0)
    {
        return -1;
    }

    if (flash_area_write(fa, offset, data, len) != 0)
    {
        flash_area_close(fa);
        return -1;
    }

    flash_area_close(fa);
    return 0;
}

static int fw_ymodem_write(uint32_t offset, const uint8_t *data, uint32_t len)
{
    uint32_t pos = 0;

    if (write_tail_len > 0u)
    {
        while (write_tail_len < FW_UPDATE_WRITE_ALIGN && pos < len)
        {
            write_tail[write_tail_len++] = data[pos++];
        }
        if (write_tail_len == FW_UPDATE_WRITE_ALIGN)
        {
            if (fw_flash_write_aligned(write_base, write_tail, FW_UPDATE_WRITE_ALIGN) != 0)
            {
                return -1;
            }
            write_base += FW_UPDATE_WRITE_ALIGN;
            write_tail_len = 0;
        }
    }

    while ((pos + FW_UPDATE_WRITE_ALIGN) <= len)
    {
        uint32_t chunk = (len - pos) & ~(FW_UPDATE_WRITE_ALIGN - 1u);

        if (fw_flash_write_aligned(write_base, data + pos, chunk) != 0)
        {
            return -1;
        }
        write_base += chunk;
        pos += chunk;
    }

    while (pos < len)
    {
        write_tail[write_tail_len++] = data[pos++];
    }

    return 0;
}

static int fw_ymodem_flush(void)
{
    if (write_tail_len == 0u)
    {
        return 0;
    }

    while (write_tail_len < FW_UPDATE_WRITE_ALIGN)
    {
        write_tail[write_tail_len++] = 0xFFu;
    }

    if (fw_flash_write_aligned(write_base, write_tail, FW_UPDATE_WRITE_ALIGN) != 0)
    {
        return -1;
    }

    write_tail_len = 0;
    write_base += FW_UPDATE_WRITE_ALIGN;
    return 0;
}

static int fw_erase_secondary(void)
{
    const struct flash_area *fa = 0;
    uint32_t off;

    if (flash_area_open(FLASH_AREA_IMAGE_SECONDARY_0, &fa) != 0)
    {
        return -1;
    }

    for (off = 0; off < fa->fa_size; off += FLASH_SECTOR_SIZE_128K)
    {
        if (flash_area_erase(fa, off, FLASH_SECTOR_SIZE_128K) != 0)
        {
            flash_area_close(fa);
            return -1;
        }
        vTaskDelay(1);
    }

    flash_area_close(fa);
    return 0;
}

static int fw_image_looks_valid(uint32_t size)
{
    const struct flash_area *fa = 0;
    struct image_header hdr;

    if (size < sizeof(hdr) || size > FW_UPDATE_MAX_SIZE)
    {
        return -1;
    }

    if (flash_area_open(FLASH_AREA_IMAGE_SECONDARY_0, &fa) != 0)
    {
        return -1;
    }

    if (flash_area_read(fa, FLASH_SECTOR_SIZE_128K, &hdr, sizeof(hdr)) != 0)
    {
        flash_area_close(fa);
        return -1;
    }

    flash_area_close(fa);
    return (hdr.ih_magic == IMAGE_MAGIC) ? 0 : -1;
}

void fw_update_run(void)
{
    uint32_t received = 0;
    char line[64];

    usb_cdc_write_str("firmware update: erasing secondary slot...\r\n");
    if (fw_erase_secondary() != 0)
    {
        usb_cdc_write_str("ERR erase\r\n");
        return;
    }

    write_base = FLASH_SECTOR_SIZE_128K;
    write_tail_len = 0;

    usb_cdc_write_str("READY\r\n");

    if (ymodem_receive(fw_ymodem_write, FW_UPDATE_MAX_SIZE, &received) != 0 ||
        fw_ymodem_flush() != 0)
    {
        usb_cdc_write_str("ERR ymodem\r\n");
        return;
    }

    if (fw_image_looks_valid(received) != 0)
    {
        usb_cdc_write_str("ERR image\r\n");
        return;
    }

    if (boot_set_pending(0) != 0)
    {
        usb_cdc_write_str("ERR pending\r\n");
        return;
    }

    snprintf(line, sizeof(line), "DONE %lu\r\n", (unsigned long)received);
    usb_cdc_write_str(line);
    usb_cdc_write_str("REBOOT\r\n");

    NVIC_SystemReset();
}
