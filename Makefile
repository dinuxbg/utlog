all : build

TARGET:=main

TARGET_MCU?=CH32V003
# Toolchain on this machine (ch32fun.mk does not auto-detect this prefix)
PREFIX?=riscv64-multilib-elf
include ch32fun/ch32fun/ch32fun.mk

build : $(TARGET).bin
clean : cv_clean
