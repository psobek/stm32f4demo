/*
 * utils.c
 *
 *  Created on: 31 mar 2025
 *      Author: psobek
 */

#include "utils.h"

extern QueueHandle_t usartQueue;

void pchar(char c)
{
    // GPIO_SetBits(GPIOD, GPIO_Pin_15);
    if (xQueueSendToBack(usartQueue, (void *)&c, (TickType_t)10) != pdPASS)
    {
    }
}

void debughex(uint32_t data)
{
    char buf[100];
    snprintf(buf, sizeof(buf), "0x%08lX", data);
    debug(buf);
}

void debugint(uint32_t data)
{
    char buf[100];
    snprintf(buf, sizeof(buf), "%ld", data);
    debug(buf);
}

void debug(char *debugstring)
{
    while (*debugstring != '\0')
    {
        pchar(*debugstring++);
    }
    pchar('\r');
    pchar('\n');
}

void heap_stats_format(char *buf, size_t len)
{
    HeapStats_t heap_stats;
    int written;

    if ((buf == NULL) || (len == 0))
    {
        return;
    }

    vPortGetHeapStats(&heap_stats);
    written = snprintf(buf, len,
                       "heap free: %u\r\n"
                       "heap min ever free: %u\r\n"
                       "heap available: %u largest: %u smallest: %u free blocks: %u min ever: %u allocs: %u frees: %u",
                       (unsigned)xPortGetFreeHeapSize(),
                       (unsigned)xPortGetMinimumEverFreeHeapSize(),
                       (unsigned)heap_stats.xAvailableHeapSpaceInBytes,
                       (unsigned)heap_stats.xSizeOfLargestFreeBlockInBytes,
                       (unsigned)heap_stats.xSizeOfSmallestFreeBlockInBytes,
                       (unsigned)heap_stats.xNumberOfFreeBlocks,
                       (unsigned)heap_stats.xMinimumEverFreeBytesRemaining,
                       (unsigned)heap_stats.xNumberOfSuccessfulAllocations,
                       (unsigned)heap_stats.xNumberOfSuccessfulFrees);
    if ((written < 0) || ((size_t)written >= len))
    {
        buf[len - 1] = '\0';
    }
}
