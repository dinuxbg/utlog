// Ultracheap temperature logger - step 1: initial skeleton based on
// ch32fun/examples_x00x/blink/

#include "ch32fun.h"
#include <stdio.h>

int main()
{
	SystemInit();

	funGpioInitAll(); // Enable GPIOs

	while(1)
	{
	}
}
