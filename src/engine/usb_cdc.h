#ifndef USB_CDC_H_
#define USB_CDC_H_

#include <stdbool.h>
#include <stdint.h>

bool usb_cdc_connected(void);
uint32_t usb_cdc_read(void *buf, uint32_t len);
uint32_t usb_cdc_write(void const *buf, uint32_t len);
void usb_cdc_write_all(void const *buf, uint32_t len);
void usb_cdc_write_str(char const *text);
int usb_cdc_read_byte(uint8_t *byte, uint32_t timeout_ms);
int usb_cdc_read_exact(void *buf, uint32_t len, uint32_t timeout_ms);
void usb_cdc_drain_rx(void);

void UsbDeviceTask(void *pvParameters);
void UsbCdcTask(void *pvParameters);

#endif /* USB_CDC_H_ */
