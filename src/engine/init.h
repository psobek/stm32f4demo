/*
 * init.h
 *
 *  Created on: 31 mar 2025
 *      Author: psobek
 */

#ifndef INIT_H_
#define INIT_H_

#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_tim.h"
#include "stm32f4xx_i2c.h"
#include "stm32f4xx_spi.h"
#include "stm32f4xx_usart.h"
#include "misc.h"

#include "appConfig.h"

void init(void);

#endif /* INIT_H_ */
