#ifndef YMODEM_H_
#define YMODEM_H_

#include <stdint.h>

typedef int (*ymodem_write_fn)(uint32_t offset, const uint8_t *data, uint32_t len);

int ymodem_receive(ymodem_write_fn write, uint32_t max_size, uint32_t *received_size);

#endif /* YMODEM_H_ */
