# Ultracheap Temperature Logger

## Overview
This is C firmware project for the CH32V003 microcontroller. It measures ambient temperature using external NTC resistor every 10 minutes. Samples are stored as signed bytes in the upper 12KB of internal flash. It is controller via UART.

## Pin Assignment

 - PD6 is UART RX pin.
 - PA2 is ADC input 0. It is connected to resistor divider. Voltage on this input is half the voltage on output pin PC2.
 - PC1 is LED output pin and wakeup input pin.
 - PC2 is the pin powering the resistor dividers. During sleep it is kept low to avoid leaking current through the resistors.
 - PC4 is ADC input 2. It is connected to NTC resistor divider. Voltage on this input depends on the ambient temperature.
 - PD5 is UART TX pin.

## Hardware Assumptions

 - Divider topology: the NTC thermistor connects PC2 to PC4, and a fixed resistor R_FIXED connects PC4 to GND. PA2 taps the midpoint of an identical divider on the PC2 side, so V(PA2) = V(PC2)/2.
 - R_FIXED = 10 kOhm, NTC nominal resistance R25 = 10 kOhm at T0 = 25 C (298.15 K), Beta = 3950.
 - With the 10-bit ADC (full scale = V(PC2) = 2 * adc0 counts):
   adc2 / (2*adc0) = R_FIXED / (R_NTC + R_FIXED), so
   R_NTC = R_FIXED * (2*adc0 - adc2) / adc2.
   Guard against adc2 == 0 (NTC open) and adc2 == 2*adc0 (NTC shorted to PC2).
 - ADC channels: PA2 = AIN0, PC4 = AIN2. Both pins must be configured as analog inputs.
 - ADC clock must not exceed 14 MHz: at 48 MHz SYSCLK set RCC ADCPRE to divide by 4 (12 MHz). Run ADC calibration after power-on.
 - LED on PC1 is active-low; boot blink is 3 cycles of 500 ms on, 500 ms off.
 - Temperature conversion uses a precomputed lookup table instead of the Beta equation on the MCU (too heavy for rv32ec). tools/gen_ntc_table.c is a host tool (host gcc, -lm) that computes R_NTC from temperature via the Beta equation and emits ntc_table.h with NTC_TABLE_LEN <R_NTC, Temperature> pairs: ntc_r[] as uint16_t in units of 100 ohm (R25=10k, B=3950, -65..64 C in 2 C steps, 66 entries — the table covers exactly the storable range (-63.5..+63.5 C)), ntc_t[] as int8_t deg C, sorted by R_NTC descending (= temperature ascending). The firmware interpolates in integer math in half-degrees C and ohms directly between the two successive table entries bracketing the measured R_NTC, clamped to -127..127 half-degrees.
 - Before each ADC read PC2 is driven high and the divider is given ~10 ms to settle; afterwards PC2 is driven low again so no DC current flows through the NTC divider during sleep. (The ADC result ratio is independent of the ADC resolution: 10-bit on CH32V003, 12-bit on CH32V002.)

## Flash Memory Map

 - CH32V003 has 16 KB flash at 0x08000000. The firmware code is limited to the lower 4 KB by a project-local linker script (utlog.ld, forked from ch32fun's ch32fun.ld); the upper 12 KB, 0x08001000..0x08003FFF (DATA_FLASH_SIZE = 12288), is the log and is never linked into.
 - 0x08001000 (AUX_BASE, first flash page): auxiliary page holding `struct aux_info { uint32_t magic; uint64_t start_timestamp; uint8_t name[32]; uint8_t interval_minutes; uint32_t lsi_cal_hz; }` (magic = 0x5AA5C3F0 marks a written page; epoch set by 'S', name by 'N', interval by 'I' — 0 means default 10 min, so it survives reboots; lsi_cal_hz = host-calibrated LSI in Hz set by 'C' (nominal 128 kHz when the AUX page was never written)), rest of the page erased (0xFF). The struct is cached in SRAM (`aux_cached`); fields accessed directly. Written only on 'S'/'N' (rare, so no wear concern). Read back at boot: if magic does not match (e.g. erased page), the cache is zeroed = "unset"; individual 0xFF bytes inside real fields are preserved.
 - 0x08001040..0x08003FFF (LOG_BASE, LOG_SIZE = 12224 bytes): samples, one byte each, oldest first.
 - Encoding: 8-bit ONE'S COMPLEMENT of the temperature in HALF-DEGREES Celsius (2x degC): range -63.5..+63.5 C with 0.5 C resolution. Erased value 0xFF ("negative zero") is the empty marker. t >= 0 stored as t (0x00..0x7F), t < 0 stored as 255+t (0x80..0xFE); valid range -127..127 half-deg.
 - Flash pages are 64 B on CH32V003 and 256 B on CH32V002 (FLASH_PAGE_SIZE). Samples are buffered in a FLASH_PAGE_SIZE RAM buffer and written in bulk: one whole page per flash_write_page(), no erase on write (each data page is programmed exactly once; erased state comes from log_reset() or factory). The page fill level is derived as sample_count % FLASH_PAGE_SIZE, not stored.
 - On boot, scan the log from LOG_BASE for the first 0xFF (empty) byte to recover the sample count, so logging survives resets. Only whole pages are ever flushed, so this is unambiguous. The count is reset to 0 only by the 'R' command.
 - When all LOG_SIZE bytes are used, stop logging (do not wrap).
 - Soft-reset counter: `softreset_counter` and its inverted copy `softreset_counter_inv` live in a `.noinit` linker section (NOLOAD, not zeroed by startup, placed right after `.bss`; the startup zeroing loop is exclusive of `_ebss`). SRAM is retained across a soft reset (NVIC_SystemReset, e.g. the 'B' command), so a matching inverted copy means soft reset -> counter incremented; a mismatch means cold boot -> counter reset to 0. Dumped in the 'T' reply.

## UART Protocol

 - USART1 on PD5 (TX) / PD6 (RX), remap 0, 115200 baud, 8N1. The USART1 pin mux is applied only after the boot LED blink: PD5 doubles as the programming pin, so it stays an undriven pull-up input for the blink window after reset.
 - All responses are ASCII HEX, uppercase, no separators, terminated by CRLF. All multi-byte values (command args and reply fields) are HEX with the MOST SIGNIFICANT nibble first.
   - On 'T': 16 hex chars = 64-bit UNIX epoch from AUX (timestamp of the FIRST sample; sample i is at epoch + i*interval); then 2 hex chars = current sample interval in minutes; then 8 hex chars = soft-reset counter (32-bit, from no-init SRAM); then 4 hex chars = total number of samples (16-bit, e.g. count 0x0123 -> "0123"); then 64 hex chars = 32-byte node name from AUX (MSB-first); then 2 hex chars per sample as a SIGNED char (two's complement) in hex, oldest first, in HALF-DEGREES C (e.g. -5.0 C -> "F6", 21.5 C -> "2B"). The one's-complement encoding used in flash is internal only; the host always sees plain signed half-degree bytes. Example: epoch=0x0102030405060708, interval=10, count=3, name="kitchen", samples 20.0, 21.5, -5.0 C -> "0102030405060708" + "0A" + "0003" + "6B69746368656E00..." + "28" + "2B" + "F6" + CRLF.
   - On 'R': reset sample count to 0, erase the whole upper 12 KB, send "OK" + CRLF.
   - On 'I': the next 2 received chars are the sleep interval between samples in minutes as one byte in HEX; only values 1..60 are valid (e.g. "0A" = 10 min, "3C" = 60 min); the new interval applies from the next sleep and is persisted in the AUX page. Send "OK" + CRLF. Invalid hex or out-of-range values are ignored without reply.
   - On 'N': the next 64 received chars are the 32-byte node name as HEX, MSB-first (byte 0 first); stored in the AUX page. Send "OK" + CRLF after the 64th char. Invalid hex is ignored without reply.
   - On 'V': reply is the firmware revision string (from the Makefile FW_REVISION) + CRLF.
   - On 'M': measure the temperature once (without logging) and send 2 hex chars = one signed char (two's complement) in HALF-DEGREES C, exactly the same representation as the samples in the 'T' reply (e.g. -5.0 C -> "F6", 21.5 C -> "2B"), CRLF terminated. The decimal conversion to degrees C happens in the host tool, keeping the firmware small.
   - On 'S': the next 16 received chars are the 64-bit UNIX epoch UTC as HEX, most significant nibble first (e.g. epoch 0x0102030405060708 -> "0102030405060708"); stored in the AUX page (survives reboot) and echoed in 'T' replies. Send "OK" + CRLF after the 16th char. Invalid hex is ignored without reply.
   - On 'c': no args. Send "b" + CRLF, wait until fully transmitted (STATR TC), then standby-sleep a fixed 125 AWU counts (= 60 s at nominal 128 kHz) with the WAKEUP pin event (EXTI line 1) disabled, i.e. ignoring the host. On wake (clock restored) send "e" + CRLF. The host measures the real time between 'b' and 'e' and sends the result back with 'C'.
   - On 'C': the next 6 received chars are the calibrated LSI frequency in Hz as HEX, MSB first (e.g. 119000 -> "01D088"); valid range 90000..165000. Stored in the AUX page (lsi_cal_hz, survives reboot) and used for all AWU sleep windows. Send "OK" + CRLF after the 6th char. Invalid hex or out-of-range values are ignored without reply.
   - On 'B': no args. Send "OK" + CRLF, wait until the reply is fully transmitted (USART STATR TC, not just TXE), then system-reset the MCU (NVIC_SystemReset). After the reset the boot code keeps PD5 (the programming pin) undriven for the 3 s boot LED blink, which opens a ~3 s window for a programmer to attach and reprogram the flash before uart_pinmux() drives PD5 as UART TX.
   - LSI timing: sleep windows are computed from the nominal 128 kHz unless the host has calibrated the real LSI via 'c'/'C' (stored in AUX as lsi_cal_hz). There is no usable on-device awake calibration: measured on real hardware, the AWU counter only counts at the real LSI in standby — while awake it ignores AWUPSC and fires at a fixed slow rate, so an awake cross-count cannot measure the LSI (the earlier "~10% awake-tap bias" was this artifact). Residual drift is corrected host-side: --fetch always writes the timestamp_interp column.

 - The MCU also wakes from sleep on UART RX so commands are answered immediately.

## Power Management

 - On startup the MCU runs from the calibrated HSI RC oscillator at 48 MHz (FUNCONF_USE_HSI, FUNCONF_HSITRIM = 0x10 factory trim, FUNCONF_SYSTEM_CORE_CLOCK = 48000000). The UART baud depends on this clock.
 - Note: on the CH32V003 the LSI (~128 kHz) cannot be selected as system clock (RCC_CFGR0.SW only offers HSI/HSE/PLL), and HSI alone draws ~200 uA. Therefore sleep uses STANDBY mode: all clocks except LSI are stopped, SRAM/register/I/O state are retained, and wake-up does NOT reset the system (clock switches to HSI after wake).
 - LSI calibration is host-assisted, not on-device: the AWU only counts at the real LSI in standby (while awake it ignores AWUPSC), so the firmware cannot measure the LSI itself. By default the nominal 128 kHz is assumed (datasheet spread 100..150 kHz, so up to ~20% interval error; measured ~119 kHz on one board, i.e. ~7% long). `utlog-ctrl.py --calibrate-clock` runs the 'c'/'C' exchange (see UART Protocol) to measure the real LSI against the host wall clock and stores it in the AUX page; the AWU sleep windows then use it. The accumulated drift is additionally corrected at fetch time by the always-on timestamp_interp column.
 - Between samples the main loop enters standby: PWR_CTLR.PDDS=1, PFIC_SCTLR.SLEEPDEEP=1, WFE. Wake sources (both EXTI events, no NVIC): the AWU (PWR auto-wakeup on EXTI line 9, clocked by LSI; AWUPSC=/61440, AWUWR=63 -> max ~30 s window per entry at 128 kHz, less at higher LSI) for timed wake, and EXTI line 1 (PC1) for immediate wake when the host connects. IMPORTANT: AWUPSC/AWUWR writes only take effect while AWUCSR.AWUEN=0, so every write must be bracketed by clearing and re-setting AWUEN (otherwise AWUWR stays at its boot value and every entry sleeps the max window). The remaining sleep time is tracked in AWU count units (LSI/61440) and each entry programs AWUWR = min(remaining-1, 63) and subtracts the actual window length, so the 6-bit clamp cannot accumulate drift; the sleep aborts early if PC1 is low. After wake, restore the 48 MHz PLL clock.
 - For lowest standby current, pins are configured right before standby entry (used pins restored after wake): all unused pins + PC1 (wake) + PD6 (UART RX) = pull-up input; PD5 (UART TX) = floating input; PA2/PC2/PC4 (divider) = ANALOG input with pull-ups OFF (a pull-up on PC2/PC4 would feed DC current through the NTC divider to GND, ~100+ uA); SWD/SDI pad released at runtime via AFIO_PCFR1.SWCFG (restored after wake; the debug option byte is NOT touched, so the chip stays reprogrammable). ADC/USART peripheral clocks are switched off during standby.
 - PC1 (after the boot blinks) is a pull-up input, configured as EXTI line 1 (port C in AFIO->EXTICR) with both edges as an EVENT (EXTI->EVENR, wakes WFE). The main loop reads the PC1 level itself to decide between UART-spin mode (pin low, host connected) and logging+sleep (pin high). The main loop reads the PC1 level directly: PC1 low (host pulling low while connected) = spin on UART only, no delay, no logging, stay at 48 MHz (UART baud is only correct at the full-speed clock); PC1 high = log one sample and sleep in the low-power clock.
 - PC2 is driven low during sleep to avoid leaking current through the dividers.
 - To reach the lowest standby current (~10 uA): use the pin config above, ADC/USART clocks off, and no WCH-Link connected while measuring (an attached programmer holds the rail at ~1.2 mA). The debug option byte is deliberately left enabled so the chip stays reprogrammable via SWD after reset.

## Host tool

 - `utlog-ctrl.py` (Python 3, standard library only - talks to the serial port via os/termios, no pyserial): `--reset` ('R'), `--set-time` ('S' with current UTC epoch), `--fetch OUT.csv` ('T'; CSV gets a `# node: <name>` comment line - the name from 'T' is UTF-8-decoded with invalid bytes replaced by '_' - plus `timestamp,temp_C` rows; the wire protocol stays UTC epoch, but CSV timestamps are reconstructed as epoch + i*interval and rendered in LOCAL time; the CSV also gets a `timestamp_interp` column: the first sample keeps the on-device epoch and the last sample is assigned the current host time as ground truth, with all times in between linearly interpolated - this corrects the accumulated LSI drift in the displayed times), `--measure` ('M'; the reply is a half-degree byte in hex, converted to decimal degC with one decimal on the host), `--reboot` ('B'; reboots the MCU, opening the ~3 s programming window after reset), `--interval MIN` ('I'), `--name NAME` ('N', 32-byte name as 64 hex), `--firmware-revision` ('V'). Default port /dev/ttyUSB0. The host must hold the WAKEUP pin (PC1) low while connected.

## Build

 - Build with the ch32fun framework (submodule in ch32fun/). Toolchain prefix on this machine is riscv64-multilib-elf (set PREFIX in the Makefile; ch32fun.mk does not auto-detect it).
 - Plain `make` must build the firmware without errors; use the `build` target (not `flash`, which needs minichlink and attached hardware).
 - Target MCU is selectable: `make` builds for CH32V003 (default), `make TARGET_MCU=CH32V002` for the pin-compatible CH32V002 (same 16K flash, 4K SRAM; ch32fun picks the matching arch/header). The AWU bit names differ between the V003 and V002 headers; main.c provides compat defines. On the V00x the ADC SWSTART trigger (EXTSEL=111) only starts a conversion when EXTTRIG (CTLR2 bit 20) is set (V00x RM 9.2.3); the V003 starts on SWSTART alone, so adc_init() sets EXTTRIG only for CH32V002/CH32V00x - without it funAnalogRead() spins forever on EOC and the first 'M' command freezes the chip.
 - ntc_table.h is generated on the host: `gcc -O2 -o tools/gen_ntc_table tools/gen_ntc_table.c -lm && tools/gen_ntc_table > ntc_table.h` (committed to the repo; regenerate only if R25/B/range change). `make` depends on ntc_table.h.
 - The Makefile sets LINKER_SCRIPT:=utlog.ld so code is confined to the lower 4 KB of flash; if the firmware outgrows 4 KB the link fails.
