all : build

TARGET:=main

TARGET_MCU?=CH32V003
# Toolchain on this machine (ch32fun.mk does not auto-detect this prefix)
PREFIX?=riscv64-multilib-elf
# Project-local linker script: code gets only the lower 8K of flash,
# the upper 8K (0x08002000+) is the sample log (see utlog.ld)
LINKER_SCRIPT:=utlog.ld
include ch32fun/ch32fun/ch32fun.mk

build : $(TARGET).bin
clean : cv_clean
