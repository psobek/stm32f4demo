#include "ymodem.h"

#include <string.h>

#include "usb_cdc.h"

#define YMODEM_SOH 0x01u
#define YMODEM_STX 0x02u
#define YMODEM_EOT 0x04u
#define YMODEM_ACK 0x06u
#define YMODEM_NAK 0x15u
#define YMODEM_CAN 0x18u
#define YMODEM_CRC 0x43u

#define YMODEM_PACKET_TIMEOUT_MS 10000u
#define YMODEM_MAX_RETRY 10u

static uint8_t packet_data[1024];

static uint16_t ymodem_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0;

    while (len-- > 0u)
    {
        crc ^= (uint16_t)(*data++) << 8;
        for (uint32_t i = 0; i < 8u; i++)
        {
            if ((crc & 0x8000u) != 0u)
            {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            }
            else
            {
                crc = (uint16_t)(crc << 1);
            }
        }
    }

    return crc;
}

static void ymodem_putc(uint8_t value)
{
    usb_cdc_write_all(&value, 1);
}

static int ymodem_read_packet(uint8_t *blk, uint32_t *data_len)
{
    uint8_t start;
    uint8_t blk_inv;
    uint8_t crc_bytes[2];
    uint32_t len;
    uint16_t crc_got;
    uint16_t crc_calc;

    if (usb_cdc_read_byte(&start, YMODEM_PACKET_TIMEOUT_MS) != 0)
    {
        return -1;
    }

    if (start == YMODEM_EOT || start == YMODEM_CAN)
    {
        *blk = start;
        *data_len = 0;
        return 0;
    }

    if (start == YMODEM_SOH)
    {
        len = 128u;
    }
    else if (start == YMODEM_STX)
    {
        len = 1024u;
    }
    else
    {
        return -1;
    }

    if (usb_cdc_read_exact(blk, 1, YMODEM_PACKET_TIMEOUT_MS) != 0 ||
        usb_cdc_read_exact(&blk_inv, 1, YMODEM_PACKET_TIMEOUT_MS) != 0)
    {
        return -1;
    }

    if (usb_cdc_read_exact(packet_data, len, YMODEM_PACKET_TIMEOUT_MS) != 0)
    {
        return -1;
    }

    if (usb_cdc_read_exact(crc_bytes, 2, YMODEM_PACKET_TIMEOUT_MS) != 0)
    {
        return -1;
    }

    if ((uint8_t)(*blk ^ blk_inv) != 0xFFu)
    {
        return -1;
    }

    crc_got = (uint16_t)(((uint16_t)crc_bytes[0] << 8) | crc_bytes[1]);
    crc_calc = ymodem_crc16(packet_data, len);
    if (crc_got != crc_calc)
    {
        return -1;
    }

    *data_len = len;
    return 0;
}

static int ymodem_parse_header(uint32_t data_len, uint32_t *file_size)
{
    uint32_t i = 0;
    uint32_t size = 0;

    while (i < data_len && packet_data[i] != 0u)
    {
        i++;
    }
    if (i == 0u || i >= data_len)
    {
        return -1;
    }

    i++;
    if (i >= data_len || packet_data[i] < '0' || packet_data[i] > '9')
    {
        return -1;
    }

    while (i < data_len && packet_data[i] >= '0' && packet_data[i] <= '9')
    {
        size = (size * 10u) + (uint32_t)(packet_data[i] - '0');
        i++;
    }

    if (size == 0u)
    {
        return -1;
    }

    *file_size = size;
    return 0;
}

int ymodem_receive(ymodem_write_fn write, uint32_t max_size, uint32_t *received_size)
{
    uint8_t blk;
    uint32_t data_len;
    uint32_t file_size = 0;
    uint32_t written = 0;
    uint8_t expected = 1;
    uint32_t retries = 0;
    int got_eot = 0;

    if (write == 0 || received_size == 0)
    {
        return -1;
    }

    *received_size = 0;

    while (retries < YMODEM_MAX_RETRY)
    {
        ymodem_putc(YMODEM_CRC);
        if (ymodem_read_packet(&blk, &data_len) == 0)
        {
            break;
        }
        retries++;
    }
    if (retries >= YMODEM_MAX_RETRY)
    {
        ymodem_putc(YMODEM_CAN);
        ymodem_putc(YMODEM_CAN);
        return -1;
    }

    if (blk != 0u || data_len == 0u || ymodem_parse_header(data_len, &file_size) != 0 ||
        file_size > max_size)
    {
        ymodem_putc(YMODEM_CAN);
        ymodem_putc(YMODEM_CAN);
        return -1;
    }

    ymodem_putc(YMODEM_ACK);
    ymodem_putc(YMODEM_CRC);

    retries = 0;
    while (retries < YMODEM_MAX_RETRY)
    {
        if (ymodem_read_packet(&blk, &data_len) != 0)
        {
            usb_cdc_drain_rx();
            ymodem_putc(YMODEM_NAK);
            retries++;
            continue;
        }

        if (data_len == 0u && blk == YMODEM_CAN)
        {
            return -1;
        }

        if (data_len == 0u && blk == YMODEM_EOT)
        {
            if (!got_eot)
            {
                ymodem_putc(YMODEM_NAK);
                got_eot = 1;
                retries = 0;
                continue;
            }

            ymodem_putc(YMODEM_ACK);
            ymodem_putc(YMODEM_CRC);

            /* Optional end-of-batch empty header. A timeout still means success. */
            if (ymodem_read_packet(&blk, &data_len) == 0 && blk == 0u)
            {
                ymodem_putc(YMODEM_ACK);
            }

            if (written < file_size)
            {
                return -1;
            }

            *received_size = file_size;
            return 0;
        }

        if (blk == expected)
        {
            uint32_t chunk = data_len;

            if (written < file_size)
            {
                if ((written + chunk) > file_size)
                {
                    chunk = file_size - written;
                }
                if (write(written, packet_data, chunk) != 0)
                {
                    ymodem_putc(YMODEM_CAN);
                    ymodem_putc(YMODEM_CAN);
                    return -1;
                }
                written += chunk;
            }

            ymodem_putc(YMODEM_ACK);
            expected++;
            retries = 0;
            got_eot = 0;
        }
        else if (blk == (uint8_t)(expected - 1u))
        {
            ymodem_putc(YMODEM_ACK);
            retries = 0;
        }
        else
        {
            ymodem_putc(YMODEM_NAK);
            retries++;
        }
    }

    ymodem_putc(YMODEM_CAN);
    ymodem_putc(YMODEM_CAN);
    return -1;
}
