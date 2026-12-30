#ifndef ACCEL_H_
#define ACCEL_H_

#include <stdbool.h>
#include <stdint.h>

bool accel_init(void);
bool accel_sample(void);
bool accel_get_tilt(float *pitch_deg, float *roll_deg);
bool accel_get_g(float *ax, float *ay, float *az);
uint8_t accel_who_am_i(void);

void AccelTask(void *pvParameters);

#endif /* ACCEL_H_ */
