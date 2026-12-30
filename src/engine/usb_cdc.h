#ifndef USB_CDC_H_
#define USB_CDC_H_

#include <stdbool.h>
#include <stdint.h>

bool usb_cdc_connected(void);
uint32_t usb_cdc_read(void *buf, uint32_t len);
uint32_t usb_cdc_write(void const *buf, uint32_t len);

void UsbDeviceTask(void *pvParameters);
void UsbCdcTask(void *pvParameters);

#endif /* USB_CDC_H_ */
