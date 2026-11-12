# Ultracheap Temperature Logger

## Overview
This is C firmware project for the CH32V003 microcontroller. It measures ambient temperature using external NTC resistor every 10 minutes. Samples are stored as signed bytes in the upper 8KB of internal flash. It is controller via UART.

## Pin Assignment

 - PD6 is UART RX pin.
 - PA2 is ADC input 0. It is connected to resistor divider. Voltage on this input is half the voltage on output pin PC2.
 - PC1 is LED output pin and wakeup input pin.
 - PC2 is the pin powering the resistor dividers. During sleep it is kept low to avoid leaking current through the resistors.
 - PC4 is ADC input 2. It is connected to NTC resistor divider. Voltage on this input depends on the ambient temperature.
 - PD5 is UART TX pin.

## Plan

Run "make" after each step to ensure the project builds without errors. Stop after each step and wait for confirmation that the changes are acceptable.

1. Start by creating initial Makefile and main.c based on the example ch32fun/examples_x00x/blink/ . Select CH32V003 MCU variant.
2. Setup the pin control (pinmux).
3. Initialize the high-speed calibrated RC clock source on main startup.
4. Add a new function "read_ntc" to read the two ADC channels and calculate R_NTC. Print R_NTC in hex from the main loop once per second. Before reading ADC, set PC2 to high and wait 10ms. After ADC reads are completed, set PC2 output to low.
5. Add new function "read_temperature", which calls "read_ntc" and calculates the current temperature. Call it from the main loop and print the value in signed decimal.
6. Add code in main to blink LED three times on boot, then leave the LED pin as high-z input.
7. Add code in main to switch to low-speed and low-power clock source while the main loop sleeps.
8. After the LED blinks, configure the LED input as edge interrupt with pull-up enabled. On falling edge disable any switching to low-speed clock. On rising edge enable it.
9. Add code to write each temperature reading in consecutive bytes in the upper 8KB of the internal flash memory. Use signed bytes to represent temperature.
10. Add code to act on received UART bytes. On receiving 'T' character, send 16-bit little-endian HEX representation of the total number of temperature samples written so far. The send HEX representations of the temperature values.
11. On receiving 'R' character reset the number of temperature samples and erase the upper 8KB of flash.
12. Change the sleep between samples to default to 10 minutes.
13. On receiving any 'a'-'z' character, change the sleep between samples to ('z' + 2 - C) number of minutes, where C is the received character.
