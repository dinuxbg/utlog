all : build

TARGET:=main

TARGET_MCU?=CH32V003
# Firmware revision string, reported by the 'V' UART command
FW_REVISION:="2026.11"
EXTRA_CFLAGS+=-DFW_REVISION=\"$(FW_REVISION)\"
# Toolchain on this machine (ch32fun.mk does not auto-detect this prefix)
PREFIX?=riscv64-multilib-elf
# Project-local linker script: code gets only the lower 4K of flash,
# the upper 12K (0x08001000+) is the sample log (see utlog.ld)
LINKER_SCRIPT:=utlog.ld
include ch32fun/ch32fun/ch32fun.mk

# NTC lookup table: built and generated on the host (not committed).
# main.c includes ntc_table.h, so it depends on it.
ntc_table.h : tools/gen_ntc_table.c
	gcc -O2 -Wall -o tools/gen_ntc_table tools/gen_ntc_table.c -lm
	tools/gen_ntc_table > $@

# ch32fun.mk compiles $(TARGET).c inside the .elf rule and uses $^ in the
# .bin rule, so the generated header must be an ORDER-ONLY prerequisite
# of the elf only (normal prerequisites would leak into $^ of the .bin
# rule and break objdump/objcopy).
$(TARGET).elf : | ntc_table.h

build : $(TARGET).bin
clean : cv_clean
	-$(RM) ntc_table.h tools/gen_ntc_table
