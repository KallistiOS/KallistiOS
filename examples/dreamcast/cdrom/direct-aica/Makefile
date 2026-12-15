TARGET = gdrom-direct-aica.elf
OBJS = direct-aica.o

all: $(TARGET)

include $(KOS_BASE)/Makefile.rules

$(TARGET): $(OBJS) $(KOS_BASE)/lib/dreamcast/libkallisti.a
	kos-cc -o $@ $(OBJS)

clean:
	rm -f $(TARGET) $(OBJS)
