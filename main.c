// Ultracheap temperature logger - step 2: pin control (pinmux)

#include "ch32fun.h"
#include <stdio.h>

// Pin assignment (see REQUIREMENTS.md)
#define PIN_UART_TX   PD5  // USART1 TX (default remap)
#define PIN_UART_RX   PD6  // USART1 RX (default remap)
#define PIN_ADC_REF   PA2  // ADC input 0, V(PA2) = V(PC2)/2
#define PIN_LED       PC1  // LED output / wakeup input
#define PIN_DIV_PWR   PC2  // powers the resistor dividers
#define PIN_ADC_NTC   PC4  // ADC input 2, NTC divider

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

int main()
{
	SystemInit();

	funGpioInitAll(); // Enable GPIOs (AFIO, GPIOA, GPIOC, GPIOD)
	pinmux_init();

	while(1)
	{
	}
}
