# KallistiOS ##version##
#
# arch/dreamcast/hardware/Makefile
# (c)2000-2001 Megan Potter
#

# Init wrapper
OBJS = hardware.o

# BIOS services
ifneq ($(KOS_SUBARCH), naomi)
	OBJS += biosfont.o cdrom.o flashrom.o g1_bus.o gaps.o gdrom_spi.o \
		cdrom_request.o cdrom_range.o gdrom_direct.o
endif

# System Calls
OBJS += syscalls.o syscall_font.o dcload.o dcload_syscalls.o dcload_syscalls_net.o

# G2
OBJS += g2dma.o rtc.o

# Sound
OBJS += spu.o

# Bus support
OBJS += asic.o g2bus.o

# Video-related
OBJS += video.o vblank.o elan.o

# CPU-related
OBJS += sq.o sq_fast_cpy.o scif.o sci.o ubc.o dmac.o wdt.o

# SPI device support
OBJS += scif-spi.o sd.o

# G1 Bus ATA support
ifneq ($(KOS_SUBARCH), naomi)
	OBJS += g1ata.o
endif

SUBDIRS = pvr maple

ifneq ($(KOS_SUBARCH), naomi)
	SUBDIRS += network modem
endif

include $(KOS_BASE)/Makefile.prefab

gdrom_direct.o: KOS_CFLAGS += -I$(KOS_BASE)/kernel/arch/dreamcast/include/dc/sound
gdrom_direct.o: gdrom_aica_load.inc gdrom_aica_reservation.inc gdrom_aica_poll.h gdrom_dma_destination.h \
	../sound/snd_mem_reservation.h
