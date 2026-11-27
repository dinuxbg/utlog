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

// No printf backend at all: main.c uses its own uart_put_* helpers, and
// without FUNCONF_USE_UARTPRINTF the putchar chain is not linked (saves
// ~80 B even when unused).
#define FUNCONF_USE_DEBUGPRINTF       0
#define FUNCONF_USE_UARTPRINTF        1
#define FUNCONF_UART_PRINTF_BAUD      115200

// No hardfault crash dump (PrintHex via DefaultIRQHandler): saves ~140 B
// of the 4 KB code region. On a fatal fault the MCU just spins.
#define FUNCONF_DEBUG_HARDFAULT       0

// Boot-time LSI calibration: measure the real LSI frequency (100..150 kHz)
// against HSI and compensate the AWU sleep windows for it. Costs ~260 B
// of flash. Enabled for testing; set to 0 to fall back to nominal 128 kHz.
#define LSI_CALIBRATE                 1

#endif
