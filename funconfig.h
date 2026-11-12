#ifndef _FUNCONFIG_H
#define _FUNCONFIG_H

// Place configuration items here, you can see a full list in ch32fun/ch32fun.h
// To reconfigure to a different processor, update TARGET_MCU in the  Makefile

// Step 3: high-speed internal RC oscillator (HSI), 48 MHz, factory-calibrated
// trim value. SystemInit() applies this at startup; the UART baud rate
// (FUNCONF_SYSTEM_CORE_CLOCK / 115200) depends on it.
#define FUNCONF_USE_HSI               1
#define FUNCONF_HSITRIM               0x10 // factory calibration value
#define FUNCONF_SYSTEM_CORE_CLOCK     48000000

#endif
