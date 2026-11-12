// Ultracheap temperature logger - step 4: read_ntc + R_NTC over UART

#include "ch32fun.h"
#include <stdio.h>

// Pin assignment (see REQUIREMENTS.md)
#define PIN_UART_TX   PD5  // USART1 TX (default remap)
#define PIN_UART_RX   PD6  // USART1 RX (default remap)
#define PIN_ADC_REF   PA2  // ADC input 0, V(PA2) = V(PC2)/2
#define PIN_LED       PC1  // LED output / wakeup input
#define PIN_DIV_PWR   PC2  // powers the resistor dividers
#define PIN_ADC_NTC   PC4  // ADC input 2, NTC divider

// Divider: R_FIXED from PC2 to PC4, NTC from PC4 to GND (REQUIREMENTS.md)
#define R_FIXED_OHM   10000UL

static void pinmux_init( void )
{
	// USART1 TX: alternate-function push-pull, RX: input with pull-up
	// (ODR bit set selects pull-up in IN_PUPD mode) so an idle or
	// disconnected line reads as marking, not noise.
	// Remap value 0 (default) keeps USART1 on PD5/PD6.
	funPinMode( PIN_UART_TX, GPIO_CFGLR_OUT_10Mhz_AF_PP );
	funPinMode( PIN_UART_RX, GPIO_CFGLR_IN_PUPD );
	GPIOD->BSHR = 1 << 6; // pull-up on PD6

	// ADC inputs must be analog (no digital input buffer, avoids leak current)
	funPinMode( PIN_ADC_REF, GPIO_CFGLR_IN_ANALOG );
	funPinMode( PIN_ADC_NTC, GPIO_CFGLR_IN_ANALOG );

	// LED output (push-pull) and divider power output, both start low
	funPinMode( PIN_LED,     GPIO_CFGLR_OUT_10Mhz_PP );
	funPinMode( PIN_DIV_PWR, GPIO_CFGLR_OUT_10Mhz_PP );
	funDigitalWrite( PIN_LED,     FUN_LOW );
	funDigitalWrite( PIN_DIV_PWR, FUN_LOW );
}

static void adc_init( void )
{
	// ADC clock must stay <= 14 MHz: 48 MHz / 4 = 12 MHz
	RCC->CFGR0 = (RCC->CFGR0 & ~RCC_ADCPRE) | RCC_ADCPRE_DIV4;

	RCC->APB2PCENR |= RCC_APB2Periph_ADC1;
	funAnalogInit(); // sample times, sw trigger, reset cal + calibrate
}

// Read both ADC channels and compute R_NTC in ohm.
// PC2 is driven high before the reads (wait 10 ms for the divider to
// settle) and low afterwards so it leaks no current during sleep.
// V(PC2) in ADC counts = 2 * adc0 (PA2 taps half of PC2), so with the
// divider R_FIXED (PC2->PC4) / NTC (PC4->GND):
//   R_NTC = R_FIXED * adc2 / (2*adc0 - adc2)
// Returns 0 if the NTC reads open/disconnected (2*adc0 == adc2).
static uint32_t read_ntc( void )
{
	funDigitalWrite( PIN_DIV_PWR, FUN_HIGH );
	Delay_Ms( 10 );

	int adc0 = funAnalogRead( 0 ); // PA2, AIN0
	int adc2 = funAnalogRead( 2 ); // PC4, AIN2

	funDigitalWrite( PIN_DIV_PWR, FUN_LOW );

	uint32_t vpc2 = 2u * (uint32_t)adc0;
	if( vpc2 <= (uint32_t)adc2 )
		return 0; // NTC open or shorted to PC2

	return (R_FIXED_OHM * (uint32_t)adc2) / (vpc2 - (uint32_t)adc2);
}

int main()
{
	SystemInit();

	funGpioInitAll(); // Enable GPIOs (AFIO, GPIOA, GPIOC, GPIOD)
	pinmux_init();
	adc_init();

	// SystemInit() called SetupUART() with TX only; enable the receiver too
	RCC->APB2PCENR |= RCC_APB2Periph_USART1;
	USART1->CTLR1 |= USART_CTLR1_RE;

	printf( "\r\nutlog step 4\r\n" );

	while(1)
	{
		uint32_t r_ntc = read_ntc();
		printf( "R_NTC = 0x%lx ohm\r\n", r_ntc );
		Delay_Ms( 1000 );
	}
}
