# KallistiOS ##version##
# Put the generated scenes.bin at the root of the boot disc.
TARGET = direct-vram.elf
HOST_CC ?= cc

.PHONY: all clean
all: $(TARGET) scenes.bin

include $(KOS_BASE)/Makefile.rules

$(TARGET): direct-vram.o $(KOS_BASE)/lib/$(KOS_ARCH)/libkallisti.a
	kos-cc -o $@ $<

direct-vram.o: scene.h

make-scenes.exe: make-scenes.c scene.h
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -o $@ $<

scenes.bin: make-scenes.exe
	./make-scenes.exe > $@.tmp && mv $@.tmp $@

clean:
	$(RM) $(TARGET) direct-vram.o make-scenes.exe scenes.bin scenes.bin.tmp
