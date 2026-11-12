// Ultracheap temperature logger - CH32V003 NTC logger with flash log
// and UART control

#include "ch32fun.h"
#include <string.h>
#include "ntc_table.h"

// The CH32V002/CH32V00x header (ch32x00xhw.h) names the AWU bits differently
// than the CH32V003 one (ch32v003hw.h); provide the V003 names when building
// for V002 so the code below is target-independent. AWUEN is AWUCSR bit 1 on
// both (ch32fun's V002 standby_autowake example uses (1 << 1)).
#if defined(CH32V002) || defined(CH32V00x)
#ifndef PWR_AWUCSR_AWUEN
#define PWR_AWUCSR_AWUEN ((uint32_t)0x00000002)
#endif
#ifndef PWR_AWUPSC_61440
#define PWR_AWUPSC_61440 PWR_AWU_Prescaler_61440
#endif
#endif

// Named constants for register fields and timings that have no header macro.
#define AWU_PSC_DIV 61440u	  // AWU prescaler divide used in standby
#define AWU_WINDOW_MAX 63u	  // AWUWR is 6-bit: max window = 64 counts
#define SCTLR_SLEEPDEEP (1u << 2) // PFIC->SCTLR bit 2: deep sleep
#define DIVIDER_SETTLE_MS 10u	  // PC2 divider settle before ADC reads
#define BOOT_BLINK_MS 500u	  // boot LED blink half-period


// Firmware revision.
#ifndef FW_REVISION
#define FW_REVISION "devel"
#endif

// Pin assignment
#define PIN_UART_TX PD5 // USART1 TX (default remap)
#define PIN_UART_RX PD6 // USART1 RX (default remap)
#define PIN_ADC_REF PA2 // ADC input 0, V(PA2) = V(PC2)/2
#define PIN_LED PC1	// LED output / wakeup input
#define PIN_DIV_PWR PC2 // powers the resistor dividers
#define PIN_ADC_NTC PC4 // ADC input 2, NTC divider

// Divider: NTC from PC2 to PC4, R_FIXED from PC4 to GND
#define R_FIXED_OHM 10000UL

// Flash layout: code is limited to the lower 4 KB by utlog.ld; the upper
// 12 KB is the log area.
//   AUX_BASE (0x08001000, first flash page): struct aux_info (see below)
//   LOG_BASE..0x08003FFF: samples, oldest first, one byte each
// Samples are buffered in RAM and whole flash pages are written
// in bulk (erases/programs in whole flash pages, see FLASH_PAGE_SIZE).
//
// Sample encoding: 8-bit ONE'S COMPLEMENT of the temperature in
// HALF-DEGREES Celsius (2x degC): range -63.5..+63.5 C, 0.5 C resolution.
// The erased-flash value 0xFF ("negative zero") is the empty marker.
//   t >= 0  -> byte = t          (0x00..0x7F)
//   t < 0   -> byte = 255 + t    (0x80..0xFE); 0xFF = empty/invalid
// Flash page size: 64 B on CH32V003, 256 B on CH32V002/CH32V00x (FTER/FTPG
// fast page ops; see the respective RM flash chapters).
#if defined(CH32V002) || defined(CH32V00x)
#define FLASH_PAGE_SIZE 256u
#else
#define FLASH_PAGE_SIZE 64u
#endif
#define AUX_BASE 0x08001000u
#define LOG_BASE (AUX_BASE + FLASH_PAGE_SIZE)
#define DATA_FLASH_SIZE                                                        \
	(12 * 1024u) // upper 12 KB of flash reserved for the log
#define LOG_SIZE (DATA_FLASH_SIZE - FLASH_PAGE_SIZE) // max samples
#define LOG_EMPTY_MARKER 0xFFu

static uint16_t sample_count; // total samples logged (incl. buffered)
static uint8_t page_buf[FLASH_PAGE_SIZE]; // RAM buffer for the current page.

// Soft-reset counter pair in a no-init section: SRAM is retained across a
// soft reset (NVIC_SystemReset, e.g. the 'B' command), so if the inverted
// copy matches, this was a soft reset and the counter is incremented; on a
// cold boot the SRAM content is random, the check fails, and the counter is
// reset to 0. Dumped in the 'T' reply.
__attribute__((section(".noinit"))) static uint32_t softreset_counter;
__attribute__((section(".noinit"))) static uint32_t softreset_counter_inv;

static void softreset_counter_init(void)
{
	if (softreset_counter_inv != ~softreset_counter) {
		softreset_counter = 0; // cold boot: SRAM was not preserved
	} else {
		softreset_counter++; // soft reset: SRAM contents were preserved
	}
	softreset_counter_inv = ~softreset_counter;
}

// t is in HALF-degrees C (2x degC), range -127..127. One's complement:
static uint8_t temp_to_byte(int t)
{
	return (t < 0) ? (uint8_t)(255 + t) : (uint8_t)t;
}

// inverse of temp_to_byte; returns half-degrees C
static int byte_to_temp(uint8_t b)
{
	if (b == LOG_EMPTY_MARKER) return 0;
	if (b <= 0x7F) return (int)b;
	return (int)b - 255;
}

static void flash_unlock(void)
{
	FLASH->KEYR = FLASH_KEY1;
	FLASH->KEYR = FLASH_KEY2;
	FLASH->MODEKEYR = FLASH_KEY1; // unlock programming
	FLASH->MODEKEYR = FLASH_KEY2;
}

// Wait for the current flash operation. Returns 0 on success, -1 on a
// write-protection error. EOP/WRPRTERR are RW1: clear them for the next op.
static int flash_wait(void)
{
	while (FLASH->STATR & FLASH_STATR_BSY)
		;
	uint32_t st = FLASH->STATR;

	FLASH->STATR = FLASH_STATR_EOP | FLASH_STATR_WRPRTERR;
	return (st & FLASH_STATR_WRPRTERR) ? -1 : 0;
}

static int flash_erase_page(uint32_t addr)
{
	FLASH->CTLR = CR_PAGE_ER;
	FLASH->ADDR = addr;
	FLASH->CTLR = CR_STRT_Set | CR_PAGE_ER;
	int ret = flash_wait();

	FLASH->CTLR &= ~CR_PAGE_ER;
	return ret;
}

// Program one whole FLASH_PAGE_SIZE-byte page from buf (FLASH_PAGE_SIZE/4
// words).
static int flash_write_page(uint32_t addr, const uint8_t *buf)
{
	FLASH->CTLR = CR_PAGE_PG;
	FLASH->CTLR = CR_BUF_RST | CR_PAGE_PG;
	if (flash_wait() < 0) {
		FLASH->CTLR &= ~CR_PAGE_PG;
		return -1;
	}
	uint32_t *dst = (uint32_t *)addr; // page-aligned flash address
	for (int i = 0; i < (int)(FLASH_PAGE_SIZE / sizeof(uint32_t)); i++) {
		// buf is uint8_t*, possibly not 32-bit aligned, and rv32ec
		// traps on unaligned access: assemble the word byte-wise (LE).
		const uint8_t *p = buf + 4 * i;
		uint32_t w = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
			     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
		dst[i] = w;
		FLASH->CTLR = CR_PAGE_PG | CR_BUF_LOAD;
		if (flash_wait() < 0) { // buffer load error
			FLASH->CTLR &= ~CR_PAGE_PG;
			return -1;
		}
	}
	// RM flow: load the whole page buffer first, then ADDR, then STRT
	FLASH->ADDR = addr;
	FLASH->CTLR = CR_PAGE_PG | CR_STRT_Set; // commit page
	int ret = flash_wait();

	FLASH->CTLR &= ~CR_PAGE_PG;

	// Verify the programmed page (RM 18.4.5 step 14): catches silent
	// corruption; on mismatch return -1 so the caller retries this slot.
	if (ret == 0) {
		const volatile uint8_t *chk = (const volatile uint8_t *)addr;
		for (int i = 0; i < (int)FLASH_PAGE_SIZE; i++) {
			if (chk[i] != buf[i]) {
				ret = -1;
				break;
			}
		}
	}
	return ret;
}

// Append one sample to the RAM buffer; when the buffer holds a full page,
// write it to flash as one bulk page write. No erase here: every data
// page is programmed exactly once, and pages are erased (0xFF) by
// log_reset()/factory state, so programming 1->0 works as-is.
static void log_write_sample(int t)
{
	if (sample_count >= LOG_SIZE) return; // log full: stop logging

	uint8_t page_fill = sample_count % FLASH_PAGE_SIZE;
	page_buf[page_fill] = temp_to_byte(t);
	sample_count++;
	if (page_fill + 1 == FLASH_PAGE_SIZE) {
		uint32_t addr =
		    LOG_BASE + (uint32_t)(sample_count - FLASH_PAGE_SIZE);
		if (flash_write_page(addr, page_buf) < 0)
			sample_count--; // write failed: retry this slot next
					// time
	}
}

// Nominal LSI frequency for the AWU sleep windows when the host has not
// calibrated it ('C' command). The AWU only counts at the real LSI in
// standby, so there is no usable awake tap for on-device calibration;
// the host-assisted value is stored in aux_cached.lsi_cal_hz.
#define LSI_NOMINAL_HZ 128000u
#define LSI_CAL_MIN_HZ 90000u  // valid range for the 'C' calibration
#define LSI_CAL_MAX_HZ 165000u // (datasheet 100..150 kHz + margin)

// AUX page (one flash page) layout: struct aux_info, rest 0xFF (erased).
// The whole struct is cached in SRAM as aux_cached; fields are accessed
// directly (aux_cached.start_timestamp, aux_cached.name).
#define AUX_NAME_LEN 32
#define AUX_MAGIC 0x5AA5C3F0u // valid-page marker
struct aux_info {
	uint32_t magic;		    // AUX_MAGIC if the page was written
	uint64_t start_timestamp;   // UNIX epoch UTC, set by 'S'
	uint8_t name[AUX_NAME_LEN]; // node name, set by 'N'
	uint8_t interval_minutes;   // sample interval, set by 'I' (0 = default)
	uint32_t lsi_cal_hz;	    // host-calibrated LSI in Hz, set by 'C'
};
// The AUX struct is written as one flash page, so it must fit in it.
_Static_assert(sizeof(struct aux_info) <= FLASH_PAGE_SIZE,
	       "aux_info must fit in one flash page");
static struct aux_info aux_cached; // zeroed = unset

#define DEFAULT_INTERVAL_MIN 10

// Write the cached aux_info struct to the AUX flash page (rest 0xFF).
static void aux_write(void)
{
	uint8_t buf[FLASH_PAGE_SIZE];
	memset(buf, 0xFF, sizeof(buf));
	aux_cached.magic = AUX_MAGIC;
	memcpy(buf, &aux_cached, sizeof(aux_cached));
	flash_erase_page(AUX_BASE);
	flash_write_page(AUX_BASE, buf);
}

// Load the aux page into aux_cached. If the page was never written
// (magic != AUX_MAGIC, e.g. fully erased 0xFF), the cache is zeroed
// (= "unset"); individual 0xFF bytes inside real fields are preserved.
static void aux_read(void)
{
	// read the whole cached struct from the aux page first
	memcpy(&aux_cached, (const void *)(volatile uint8_t *)AUX_BASE,
	       sizeof(aux_cached));
	// then check the magic; if the page was never written (erased 0xFF),
	// zero the cache (= "unset") and apply defaults
	if (aux_cached.magic != AUX_MAGIC) {
		memset(&aux_cached, 0, sizeof(aux_cached));
		aux_cached.interval_minutes = DEFAULT_INTERVAL_MIN;
		aux_cached.lsi_cal_hz = LSI_NOMINAL_HZ;
	}
}

// Recover the sample count after reset: the log holds whole flushed
// pages of one's-complement bytes, so scanning for the first empty
// (0xFF) byte gives the count. (Epoch/name/interval come from aux_read().)
static void log_init(void)
{
	volatile uint8_t *log = (volatile uint8_t *)LOG_BASE;
	sample_count = 0;
	while (sample_count < LOG_SIZE && log[sample_count] != LOG_EMPTY_MARKER)
		sample_count++;
	// only whole pages are ever flushed, so sample_count % FLASH_PAGE_SIZE
	// is the (always zero) fill of page_buf; nothing else to init
}

// Erase the whole upper 12 KB (aux page included) and reset the log
// ('R' command). Afterwards the aux page reads as erased (magic mismatch
// on next boot -> defaults).
static void log_reset(void)
{
	for (uint32_t addr = AUX_BASE; addr < AUX_BASE + DATA_FLASH_SIZE;
	     addr += FLASH_PAGE_SIZE)
		flash_erase_page(addr);
	sample_count = 0;
}

// Sleep is STANDBY mode - the only mode where LSI (~128 kHz) runs and
// HSI (which alone draws ~200 uA) is stopped. On the CH32V003 LSI cannot
// be SYSCLK; in standby all clocks except LSI are stopped, SRAM and
// registers are retained, and the AWU (clocked by LSI) wakes the chip
// without a reset. PC1 edges (EXTI line 1) also wake it, so the host
// pulling PC1 low aborts the sleep immediately.

// True when the device may enter low-power sleep: PC1 (WAKEUP/LED pin)
// high, i.e. the host is not pulling it low.
static inline int lowpower_mode_enabled(void)
{
	return funDigitalRead(PIN_LED) != 0;
}

// Elapsed SysTick ticks since t0. funSysTick32() is SysTick->CNT, a
// free-running 32-bit DOWN-counter (cf. funSysTick64 in ch32fun.c), so
// elapsed is (t0 - now) mod 2^32; plain unsigned subtraction is the
// wrap-safe form. (now - t0) would be the negative wrap, i.e. garbage.
static uint32_t systick_elapsed(uint32_t t0)
{
	return t0 - funSysTick32();
}

static void standby_sleep_once(void);
static void clock_restore_after_standby(void);

// Sleep the configured interval minutes in standby (LSI/AWU clocked).
// One standby entry covers at most 64 AWU counts (AWUWR is 6-bit), so
// longer intervals are a loop of standby entries; PC1 low aborts
// immediately. The remaining time is tracked in AWU count units
// (LSI/61440 each) and decremented by the ACTUAL window programmed, so
// the 6-bit clamp does not accumulate drift when the real LSI is high
// and the max window per entry drops below the nominal ~30 s chunk.
static void sleep_lowpower(void)
{
	// 60 min max: 3600 * 150000 = 5.4e8 < 2^32, 32-bit is enough.
	uint32_t remaining = ((uint32_t)aux_cached.interval_minutes * 60u *
			      aux_cached.lsi_cal_hz) /
			     AWU_PSC_DIV; // AWU counts
	while (remaining && lowpower_mode_enabled()) {
		uint32_t w = remaining - 1;
		if (w > AWU_WINDOW_MAX) w = AWU_WINDOW_MAX; // AWUWR is 6-bit
		// AWUWR/AWUPSC writes only stick with AWUEN=0: toggle it around
		// the write, else the window stays at the boot value (63) and
		// every entry sleeps the max window.
		PWR->AWUCSR &= ~PWR_AWUCSR_AWUEN;
		PWR->AWUWR = (PWR->AWUWR & ~AWUWR_MASK) | w;
		PWR->AWUCSR |= PWR_AWUCSR_AWUEN;
		standby_sleep_once();
		clock_restore_after_standby();
		remaining -= (w + 1); // actual window length in AWU counts
	}
}

// Standby sleep for a fixed 125 AWU counts = 60 s at the
// nominal 128 kHz (125 * 61440 = 60 * 128000),
// ignoring the WAKEUP pin (EXTI line 1 event disabled).
#define CAL_AWU_COUNTS 125u
static void cal_sleep_awu(void)
{
	uint32_t counts = CAL_AWU_COUNTS;
	EXTI->EVENR &= ~EXTI_Line1; // ignore WAKEUP (PC1) during calibration
	while (counts) {
		uint32_t w = counts - 1;
		if (w > AWU_WINDOW_MAX) w = AWU_WINDOW_MAX; // AWUWR is 6-bit
		PWR->AWUCSR &= ~PWR_AWUCSR_AWUEN;
		PWR->AWUWR = (PWR->AWUWR & ~AWUWR_MASK) | w;
		PWR->AWUCSR |= PWR_AWUCSR_AWUEN;
		standby_sleep_once();
		clock_restore_after_standby();
		counts -= (w + 1);
	}
	EXTI->EVENR |= EXTI_Line1;
	EXTI->INTFR = EXTI_Line1;
}

// One-time setup of LSI + AWU + standby wake sources.
static void standby_init(void)
{
	RCC->APB1PCENR |= RCC_APB1Periph_PWR;

	// Enable LSI and wait for it to stabilize, bounded to ~1 s (datasheet
	// startup is 80 us typ, but allow a slow VDD ramp on a fresh board):
	// a dead LSI must not hang the boot (SysTick @ HCLK/8, wrap-safe).
	RCC->RSTSCKR |= RCC_LSION;
	uint32_t lsi_t0 = funSysTick32();
	while ((RCC->RSTSCKR & RCC_LSIRDY) == 0) {
		if (systick_elapsed(lsi_t0) >
		    1000u * (FUNCONF_SYSTEM_CORE_CLOCK / 8000u))
			break; // LSI failed to start
	}
	// AWU event on EXTI line 9, falling edge (the AWU pulses it)
	EXTI->EVENR |= EXTI_Line9;
	EXTI->FTENR |= EXTI_Line9;

	// AWU time base: LSI / 61440 (max prescaler). The actual window per
	// standby entry is programmed from the measured LSI frequency in
	// sleep_lowpower() (AWUWR = remaining AWU counts - 1, clamped to 63).
	PWR->AWUPSC = (PWR->AWUPSC & ~AWUPSC_MASK) | PWR_AWUPSC_61440;
	PWR->AWUWR = (PWR->AWUWR & ~AWUWR_MASK) | AWU_WINDOW_MAX;
	PWR->AWUCSR |= PWR_AWUCSR_AWUEN;
}

// USART1 register init, independent of ch32fun's SetupUART(): SystemInit()
// only calls SetupUART() when a FUNCONF_USE_*PRINTF backend is enabled, so
// with all of them off we must configure the USART ourselves. 115200 8N1,
// TX+RX enabled. The pin mux is done separately in uart_pinmux().
#define UART_BAUD 115200u
static void uart_init(void)
{
	RCC->APB2PCENR |= RCC_APB2Periph_USART1;
	USART1->CTLR1 = USART_WordLength_8b | USART_Parity_No | USART_Mode_Tx |
			USART_Mode_Rx;
	USART1->CTLR2 = USART_StopBits_1;
	USART1->CTLR3 = USART_HardwareFlowControl_None;
	USART1->BRR = (FUNCONF_SYSTEM_CORE_CLOCK + UART_BAUD / 2) / UART_BAUD;
	USART1->CTLR1 |= USART_CTLR1_UE;
}

// USART1 pins, remap 0 (default PD5/PD6). Called after the boot LED blink
// so PD5 is not driven while the programmer may be attached.
static void uart_pinmux(void)
{
	// TX: alternate-function push-pull; RX: input with pull-up (ODR bit
	// set selects pull-up in IN_PUPD mode) so an idle or disconnected
	// line reads as marking, not noise.
	funPinMode(PIN_UART_TX, GPIO_CFGLR_OUT_10Mhz_AF_PP);
	funPinMode(PIN_UART_RX, GPIO_CFGLR_IN_PUPD);
	GPIOD->BSHR = 1 << 6; // pull-up on PD6
}

// Lowest-current pin config for standby (cf. ch32fun's standby_autowake
// example, adapted for our circuit):
//  - all pins pull-up input (no floating digital buffers); nothing is
//    connected to the UART pins in low-power mode, so their pull-ups
//    draw no current and give the inputs a defined level
//  - PA2/PC2/PC4 (divider) analog input, pull-ups OFF: with pull-ups the
//    ~40 kOhm resistors would feed DC current through NTC + R_FIXED to
//    GND (~60-100 uA) - the board-specific leak the bare example lacks.
//  - SWD pad stays enabled (chip remains reprogrammable; the example
//    measures ~10 uA with SWD on).
static void standby_pins_lowpower(void)
{
	GPIOA->CFGLR = 0x88888888;
	GPIOA->BSHR = 0xFFFF;
	GPIOC->CFGLR = 0x88888888;
	GPIOC->BSHR = 0xFFFF;
	GPIOD->CFGLR = 0x88888888;
	GPIOD->BSHR = 0xFFFF;
	funPinMode(PIN_ADC_REF, GPIO_CFGLR_IN_ANALOG); // PA2
	funPinMode(PIN_DIV_PWR, GPIO_CFGLR_IN_ANALOG); // PC2
	funPinMode(PIN_ADC_NTC, GPIO_CFGLR_IN_ANALOG); // PC4

	// Power down the analog/serial blocks we enabled at boot and cut
	// their clocks (the standby_autowake example never enables them).
	// GPIO/AFIO clocks stay on - EXTI wake needs AFIO.
	ADC1->CTLR2 &= ~ADC_ADON;	  // ADC off
	USART1->CTLR1 &= ~USART_CTLR1_UE; // USART off
	RCC->APB2PCENR &= ~(RCC_APB2Periph_ADC1 | RCC_APB2Periph_USART1);
}

// Restore the pins used by the application after standby.
static void standby_pins_restore(void)
{
	uart_pinmux(); // PD5 AF TX, PD6 pull-up RX
	funPinMode(PIN_ADC_REF, GPIO_CFGLR_IN_ANALOG); // PA2
	funPinMode(PIN_ADC_NTC, GPIO_CFGLR_IN_ANALOG); // PC4
	funPinMode(PIN_LED, GPIO_CFGLR_IN_PUPD); // PC1 pull-up (EXTI source)
	GPIOC->BSHR = 1 << 1;
	funPinMode(PIN_DIV_PWR, GPIO_CFGLR_OUT_10Mhz_PP); // PC2 output, low
	funDigitalWrite(PIN_DIV_PWR, FUN_LOW);
}

// Enter standby for up to one AWU window (~30 s). Wake sources: AWU
// (EXTI line 9 event) or PC1 edge (EXTI line 1 event), both via WFE.
// Returns after wake; clock is HSI again (standby wake switches to HSI,
// no reset, registers/SRAM retained).
static void standby_sleep_once(void)
{
	standby_pins_lowpower(); // pin writes need the GPIO/AFIO clocks

	// Standby entry as in ch32fun's standby_autowake example (~10 uA):
	// PDDS + SLEEPDEEP, then WFE (ch32fun's __WFE sets WFE mode + SEV in
	// PFIC->SCTLR around the wfi).
	PWR->CTLR |= PWR_CTLR_PDDS;	 // standby on power-down
	PWR->AWUCSR |= PWR_AWUCSR_AWUEN; // timed wake; idempotent, guards
					 // against AWUEN being cleared
	PFIC->SCTLR |= SCTLR_SLEEPDEEP;	 // SLEEPDEEP

	EXTI->INTFR = EXTI_Line9 | EXTI_Line1; // clear pending before sleeping
	__WFE(); // wake on EXTI event (AWU line 9 / PC1 line 1)
	PFIC->SCTLR &= ~SCTLR_SLEEPDEEP;       // back to sleep mode after wake
	EXTI->INTFR = EXTI_Line9 | EXTI_Line1; // clear pending after wake
	// Full clock/peripheral/pin restore is done by the caller via
	// clock_restore_after_standby() (needs GPIO/AFIO clocks for pin
	// writes).
}

// Full restore after standby wake: the wake leaves SYSCLK on HSI with
// the PLL off. Like ch32fun's standby_autowake example, call SystemInit()
// (re-runs the 48 MHz PLL setup), then re-apply what SystemInit() does
// not cover (USART registers are retained in standby, but UE was cleared
// before sleeping, so uart_init() re-enables it).
static void clock_restore_after_standby(void)
{
	// Re-enable the APB2 clocks cut before standby FIRST (register
	// writes need them), then SystemInit (PLL + SetupUART), then power
	// the blocks back on, then restore the pins.
	RCC->APB2PCENR |= RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC |
			  RCC_APB2Periph_GPIOD | RCC_APB2Periph_AFIO |
			  RCC_APB2Periph_ADC1 | RCC_APB2Periph_USART1;

	SystemInit(); // 48 MHz PLL + SysTick (SetupUART only runs with a
		      // *PRINTF backend)

	uart_init(); // full USART1 re-init (standby_pins_lowpower() cleared UE)
	ADC1->CTLR2 |= ADC_ADON;
	standby_pins_restore();
}

static void pinmux_init(void)
{
	// All unused pins to pull-up input first, so no floating digital
	// input buffer can draw current in standby. Used pins are then
	// reconfigured below.
	GPIOA->CFGLR = 0x88888888;
	GPIOA->BSHR = 0xFFFF;
	GPIOC->CFGLR = 0x88888888;
	GPIOC->BSHR = 0xFFFF;
	GPIOD->CFGLR = 0x88888888;
	GPIOD->BSHR = 0xFFFF;

	// USART1 pins are set up in uart_pinmux() after the boot LED blink:
	// PD5 doubles as the programming pin, so it must stay undriven
	// (pull-up input from the sweep above) during the blink window.

	// ADC inputs must be analog (no digital input buffer, avoids leak
	// current)
	funPinMode(PIN_ADC_REF, GPIO_CFGLR_IN_ANALOG);
	funPinMode(PIN_ADC_NTC, GPIO_CFGLR_IN_ANALOG);

	// LED output (push-pull) for the boot blink; after the blink it is
	// left as high-z input, which the host can pull low externally.
	// Divider power output starts low.
	funPinMode(PIN_LED, GPIO_CFGLR_OUT_10Mhz_PP);
	funPinMode(PIN_DIV_PWR, GPIO_CFGLR_OUT_10Mhz_PP);
	funDigitalWrite(PIN_LED, FUN_LOW);
	funDigitalWrite(PIN_DIV_PWR, FUN_LOW);
}

static void adc_init(void)
{
	// ADC clock must stay <= 14 MHz: 48 MHz / 4 = 12 MHz
	RCC->CFGR0 = (RCC->CFGR0 & ~RCC_ADCPRE) | RCC_ADCPRE_DIV4;

	RCC->APB2PCENR |= RCC_APB2Periph_ADC1;
	funAnalogInit(); // sample times, sw trigger, reset cal + calibrate
#if defined(CH32V002) || defined(CH32V00x)
	// V00x RM 9.2.3: EXTSEL=111 (SWSTART) is an "external event"
	// trigger source and only starts a conversion when EXTTRIG=1;
	// without it funAnalogRead() spins forever on EOC. (The V003 starts
	// on SWSTART alone, so ch32fun does not set EXTTRIG for it.)
	ADC1->CTLR2 |= ADC_EXTTRIG;
#endif
}

// Read both ADC channels and compute R_NTC in ohm.
// PC2 is driven high before the reads (wait 10 ms for the divider to
// settle) and low afterwards so it leaks no current during sleep.
// V(PC2) in ADC counts = 2 * adc0 (PA2 taps half of PC2). Divider is
// NTC (PC2->PC4) over R_FIXED (PC4->GND), so:
//   adc2 / vpc2 = R_FIXED / (R_NTC + R_FIXED)
//   => R_NTC = R_FIXED * (vpc2 - adc2) / adc2
// Returns 0 if the NTC reads open/disconnected (adc2 == 0).
static uint32_t read_ntc(void)
{
	funDigitalWrite(PIN_DIV_PWR, FUN_HIGH);
	Delay_Ms(DIVIDER_SETTLE_MS);

	int adc0 = funAnalogRead(0); // PA2, AIN0
	int adc2 = funAnalogRead(2); // PC4, AIN2

	funDigitalWrite(PIN_DIV_PWR, FUN_LOW);

	uint32_t vpc2 = 2u * (uint32_t)adc0;
	if (adc2 == 0 || vpc2 <= (uint32_t)adc2)
		return 0; // NTC open (adc2 == 0) or shorted to PC2 (adc2 ==
			  // vpc2)

	return (R_FIXED_OHM * (vpc2 - (uint32_t)adc2)) / (uint32_t)adc2;
}

// Temperature in HALF-degrees C (2x degC) from R_NTC (ohm) by linear
// interpolation in the ntc_table.h lookup table. ntc_r[] is in units of
// 100 ohm and sorted descending (= temperature ascending), so the two
// entries bracketing R are successive. Result is clamped to the table
// range and to -127..127 half-degrees (one's-complement storage range;
// 0xFF is the empty marker and -128 would alias +127).
static int read_temperature(uint32_t r_ntc)
{
	if (r_ntc == 0) return -127; // read_ntc() returned 0: NTC open/shorted

	// Interpolate in ohm domain against ntc_r[]*100 (table stores R in
	// 100-ohm units) to avoid quantization. Result in half-degrees C.
	// The table spans -65..+65 C, i.e. -130..+130 half-degrees, wider
	// than the -127..127 storage range, so the out-of-table returns
	// must be clamped too (else -130 stores as 0x7D = +62.5 C on the
	// host: sign flip).
	uint32_t ru = r_ntc;
	int h;
	if (ru >= (uint32_t)ntc_r[0] * 100u) {
		h = ntc_t[0] * 2;
		return h < -127 ? -127 : h;
	}
	if (ru <= (uint32_t)ntc_r[NTC_TABLE_LEN - 1] * 100u) {
		h = ntc_t[NTC_TABLE_LEN - 1] * 2;
		return h > 127 ? 127 : h;
	}

	// Find i with ntc_r[i]*100 >= ru > ntc_r[i+1]*100
	int i = 0;
	while (ru <= (uint32_t)ntc_r[i + 1] * 100u)
		i++;

	// h = h[i] + (h[i+1]-h[i]) * (r[i]-ru) / (r[i]-ru[i+1]),
	// h[k] = 2*ntc_t[k] (half-deg C), r[k] = 100*ntc_r[k] (ohms).
	int32_t dr = (int32_t)ntc_r[i] * 100 - (int32_t)ntc_r[i + 1] * 100;
	int32_t dh = (int32_t)ntc_t[i + 1] * 2 - (int32_t)ntc_t[i] * 2;
	h = (int32_t)ntc_t[i] * 2 +
	    dh * ((int32_t)ntc_r[i] * 100 - (int32_t)ru) / dr;

	if (h < -127) h = -127;
	if (h > 127) h = 127;
	return (int)h;
}

// Blink the LED 3 times (500 ms on, 500 ms off, driven low on
// PC1), then release the pin to a pull-up input (high-z externally, the
// host can pull it low).
static void led_boot_blink(void)
{
	for (int i = 0; i < 3; i++) {
		funPinMode(PIN_LED, GPIO_CFGLR_OUT_10Mhz_PP); // output to drive
		funDigitalWrite(PIN_LED, FUN_LOW); // LED on (drive low)
		Delay_Ms(BOOT_BLINK_MS);
		funPinMode(PIN_LED, GPIO_CFGLR_IN_PUPD); // release, pull-up
		GPIOC->BSHR = 1 << 1;
		Delay_Ms(BOOT_BLINK_MS);
	}
}

// UART TX helpers: one uppercase hex char (uart_put_hex8 = 2 chars/byte).
static void uart_put_hex4(uint8_t v)
{
	const char *h = "0123456789ABCDEF";
	char c = h[v & 0xF];
	while ((USART1->STATR & USART_STATR_TXE) == 0)
		;
	USART1->DATAR = (uint8_t)c;
}

static void uart_put_hex8(uint8_t v)
{
	uart_put_hex4(v >> 4);
	uart_put_hex4(v);
}

static void uart_put_str(const char *s)
{
	while (*s) {
		while ((USART1->STATR & USART_STATR_TXE) == 0)
			;
		USART1->DATAR = (uint8_t)*s++;
	}
}

// Multi-byte values go on the wire as HEX, most significant nibble first.
static void uart_put_hex16(uint16_t v)
{
	uart_put_hex8((uint8_t)(v >> 8));
	uart_put_hex8((uint8_t)(v & 0xFF));
}

static void uart_put_hex32(uint32_t v)
{
	uart_put_hex16((uint16_t)(v >> 16));
	uart_put_hex16((uint16_t)(v & 0xFFFF));
}

static void uart_put_hex64(uint64_t v)
{
	for (int i = 7; i >= 0; i--)
		uart_put_hex8((uint8_t)(v >> (4 * i * 2)));
}

// 'T' reply, CRLF terminated, all multi-byte values as HEX MSB-first:
//   16 hex chars = 64-bit UNIX epoch from AUX (time of the FIRST sample;
//                  timestamps of later samples = epoch + i*interval)
//   2 hex chars  = sample interval in minutes (current setting)
//   8 hex chars  = soft-reset counter (32-bit, from .noinit SRAM)
//   4 hex chars  = sample count (16-bit)
//   64 hex chars = node name, 32 bytes MSB-first (from AUX, 'N' command)
//   then 2 hex chars per sample, oldest first, as SIGNED CHAR (two's
//   complement) in hex, in HALF-DEGREES C (e.g. -5.0 C -> "F6"); the host
//   never sees the internal one's-complement storage encoding. Flushed
//   samples are decoded from flash, the not yet flushed tail
//   (sample_count % FLASH_PAGE_SIZE bytes) from page_buf.
static void cmd_send_log(void)
{
	uint16_t flushed = sample_count - (sample_count % FLASH_PAGE_SIZE);

	uart_put_hex64(aux_cached.start_timestamp); // epoch, MSB-first hex
	uart_put_hex8(aux_cached.interval_minutes); // interval in minutes
	uart_put_hex32(softreset_counter); // soft-reset counter, MSB-first hex
	uart_put_hex16(sample_count);	   // count, MSB-first hex
	for (int k = 0; k < AUX_NAME_LEN; k++) // node name, 32 bytes
		uart_put_hex8(aux_cached.name[k]);
	for (uint16_t i = 0; i < flushed; i++) {
		uint8_t raw = ((volatile uint8_t *)LOG_BASE)[i];
		if (raw == LOG_EMPTY_MARKER)
			break; // should not happen (count is consistent), but
			       // stay safe
		uart_put_hex8((uint8_t)(int8_t)byte_to_temp(raw));
	}
	for (uint16_t i = 0; i < sample_count - flushed; i++)
		uart_put_hex8((uint8_t)(int8_t)byte_to_temp(page_buf[i]));
	uart_put_str("\r\n");
}

// 'M' reply: measure once and send the temperature as 2 HEX chars = one
// signed byte (two's complement) in HALF-DEGREES C - exactly the same
// representation as the samples in the 'T' log dump (e.g. -5.0 C -> "F6",
// 21.5 C -> "2B") - CRLF terminated. The host tool converts to decimal
// degrees C. Does not log the sample.
static void cmd_measure(void)
{
	int half = read_temperature(read_ntc()); // half-degrees C
	uart_put_hex8((uint8_t)(int8_t)half);
	uart_put_str("\r\n");
}

// 'B' reply: acknowledge with "OK" + CRLF, wait until the reply has fully
// left the UART (TC, not just TXE, so the reset cannot cut it off), then
// system-reset the MCU. After the reset the boot code keeps PD5 (the
// programming pin) undriven for the 3 s LED blink window, which opens a
// ~3 s window for a programmer to attach and reprogram the flash before
// uart_pinmux() drives PD5 as UART TX. Does not return.
static void cmd_reboot(void)
{
	uart_put_str("OK\r\n");
	while ((USART1->STATR & USART_STATR_TC) == 0)
		;
	NVIC_SystemReset();
}

// UART command receiver state machine. Each received byte is appended to
// rxbuf; rxbuf[0] is the command char. When a command is complete it is
// handled and the state is reset, ready for the next command.
// Longest command is 'N': 1 cmd char + 32 hex arg chars.
struct uart_cmd_state {
	char rxbuf[65]; // 'N' takes 1 cmd char + 64 hex arg chars
	int i;		// number of bytes received for the current command
} uart_cmd;

static void uart_cmd_reset(void)
{
	uart_cmd.rxbuf[0] = 0;
	uart_cmd.i = 0;
}

// One hex char -> value 0..15, or -1 if not a hex digit.
static int hexval(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

// Parse 2*nbytes hex chars (MSB first) from str into dst, which points to
// an nbytes-byte integer; the first hex pair is the most significant byte,
// stored at the offset that makes the integer value correct for the target
// endianness. For byte arrays (e.g. the node name) call it with nbytes = 1
// per byte to keep the order. Returns 0 on success, -1 on invalid hex
// (like hexval).
static int parse_hex_number(void *dst, const char *str, int nbytes)
{
	uint8_t *d = (uint8_t *)dst;

	for (int i = 0; i < nbytes; i++) {
		int hi = hexval(str[2 * i]);
		int lo = hexval(str[2 * i + 1]);
		int off;

		if (hi < 0 || lo < 0) return -1;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		off = i;
#else
		off = nbytes - 1 - i;
#endif
		d[off] = (uint8_t)((hi << 4) | lo);
	}
	return 0;
}

// Handle the command in uart_cmd.rxbuf. Each case calls uart_cmd_reset()
// itself when the command is complete; 'S' and 'I' wait for their args.
static void uart_cmd_handle(void)
{
	switch (uart_cmd.rxbuf[0]) {
	case 'T':
		cmd_send_log();
		uart_cmd_reset();
		break;
	case 'M':
		cmd_measure();
		uart_cmd_reset();
		break;
	case 'V':
		uart_put_str(FW_REVISION "\r\n");
		uart_cmd_reset();
		break;
	case 'R':
		// Reset the sample count and erase the upper 12 KB
		log_reset();
		uart_put_str("OK\r\n");
		uart_cmd_reset();
		break;
	case 'B':
		cmd_reboot(); // sends OK, then system-resets; does not
			      // return
		uart_cmd_reset();
		break;
	case 'c':
		// Host-assisted LSI calibration: reply 'b', sleep 60 s
		// (nominal) in standby ignoring WAKEUP, then reply 'e'.
		// The host measures the real elapsed time between 'b'
		// and 'e' and sends the resulting LSI frequency back
		// with 'C'.
		uart_put_str("b\r\n");
		while ((USART1->STATR & USART_STATR_TC) == 0)
			; // 'b' fully sent
		cal_sleep_awu();
		uart_put_str("e\r\n");
		uart_cmd_reset();
		break;
	case 'C':
		// args: 6 hex chars = calibrated LSI frequency in Hz
		// (MSB first), valid range 90000..165000 (datasheet
		// 100..150 kHz + margin)
		if (uart_cmd.i == 1 + 6) {
			uint32_t h = 0;

			if (parse_hex_number(&h, &uart_cmd.rxbuf[1], 3) == 0 &&
			    h >= LSI_CAL_MIN_HZ && h <= LSI_CAL_MAX_HZ) {
				aux_cached.lsi_cal_hz = h;
				aux_write(); // persist to the aux page
				uart_put_str("OK\r\n");
			}
			// invalid hex or out of range: ignore without
			// reply
			uart_cmd_reset();
		}
		break; // otherwise: need more arg bytes
	case 'S':
		// args: 2*sizeof(start_timestamp) hex chars = 64-bit
		// UNIX epoch UTC (MSB first)
		if (uart_cmd.i ==
		    1 + 2 * (int)sizeof(aux_cached.start_timestamp)) {
			if (parse_hex_number(
				&aux_cached.start_timestamp, &uart_cmd.rxbuf[1],
				sizeof(aux_cached.start_timestamp)) == 0) {
				aux_write(); // persist to the aux page
				uart_put_str("OK\r\n");
			}
			// invalid hex: ignore without reply
			uart_cmd_reset();
		}
		break; // otherwise: need more arg bytes
	case 'N':
		// args: AUX_NAME_LEN*2 hex chars = node name, MSB-first
		// (byte 0 first)
		if (uart_cmd.i == 1 + AUX_NAME_LEN * 2) {
			int valid = 1;

			// byte array: parse one byte at a time to keep
			// the order (nbytes = 1 -> no byte reversal)
			for (int k = 0; k < AUX_NAME_LEN && valid; k++)
				valid = parse_hex_number(
					    &aux_cached.name[k],
					    &uart_cmd.rxbuf[1 + 2 * k], 1) == 0;
			if (valid) {
				aux_write(); // persist to the aux page
					     // (epoch kept in cache)
				uart_put_str("OK\r\n");
			} else {
				memset(aux_cached.name, 0, AUX_NAME_LEN);
			}
			uart_cmd_reset();
		}
		break; // otherwise: need more arg bytes
	case 'I':
		// args: 2 hex chars = interval in minutes, only 1..60
		// valid
		if (uart_cmd.i == 1 + 2) {
			uint8_t v = 0;

			if (parse_hex_number(&v, &uart_cmd.rxbuf[1], 1) == 0 &&
			    v >= 1 && v <= 60) {
				// Applies from the next sleep.
				aux_cached.interval_minutes = v;
				aux_write(); // persist interval to the
					     // aux page
				uart_put_str("OK\r\n");
			}
			// invalid value: ignore without reply
			uart_cmd_reset();
		}
		break; // otherwise: need more arg bytes
	default:
		// unknown commands are ignored
		uart_cmd_reset();
		break;
	}
}

// Poll UART RX and run the command state machine. Called from the main loop.
static void uart_poll(void)
{
	while ((USART1->STATR & USART_STATR_RXNE) != 0) {
		char c = (char)USART1->DATAR;
		// i == 0 writes rxbuf[0], i.e. the command char slot
		if (uart_cmd.i < (int)sizeof(uart_cmd.rxbuf)) {
			uart_cmd.rxbuf[uart_cmd.i] = c;
			uart_cmd.i++;
		}

		uart_cmd_handle();
	}
}

// PC1 as pull-up input and EXTI line 1 on port C, both edges as an
// EVENT: a pin change wakes standby (WFE) immediately.
static void init_exti_wakeup(void)
{
	funPinMode(PIN_LED, GPIO_CFGLR_IN_PUPD);
	GPIOC->BSHR = 1 << 1; // ODR bit = pull-up in IN_PUPD mode

	AFIO->EXTICR = (AFIO->EXTICR & ~AFIO_EXTICR_EXTI1) | (2 << 2); // port C
	EXTI->RTENR |= EXTI_Line1;
	EXTI->FTENR |= EXTI_Line1;
	// event (not interrupt) wake: wakes WFE in standby, no NVIC enable
	EXTI->EVENR |= EXTI_Line1;
	EXTI->INTFR = EXTI_Line1; // clear pending
}

int main()
{
	softreset_counter_init(); // first: detects cold boot vs soft reset
	SystemInit();

	funGpioInitAll(); // Enable GPIOs (AFIO, GPIOA, GPIOC, GPIOD)
	pinmux_init();
	adc_init();
	led_boot_blink();
	init_exti_wakeup();

	// LSI + AWU + standby wake sources (timed standby wakeups via AWU).
	standby_init();

	// SystemInit() will not setup the USART (no *PRINTF backend enabled).
	// So configure it ourselves: 115200 8N1, TX+RX.
	uart_init();

	// Mux the UART pins only after the USART is fully configured and
	// enabled (UE=1, idling high). uart_pinmux() must stay after the
	// blink (PD5 is the programming pin during the window), but driving
	// PD5 as AF output while the USART is still off makes the AF driver
	// glitch the line low on the V00x - the host then decodes a spurious
	// 0x00 byte. With UE set first, the pin starts from idle-high.
	uart_pinmux();

	flash_unlock();
	log_init();
	aux_read();

	while (1) {
		if (!lowpower_mode_enabled()) {
			// PC1 held low by the host: stay at full 48 MHz clock
			// (UART baud is only correct there) and only service
			// the UART. No delay, no logging.
			uart_poll(); // act on received UART bytes
			continue;
		}

		log_write_sample(read_temperature(read_ntc()));
		sleep_lowpower(); // standby sleep for the configured interval
	}
}
