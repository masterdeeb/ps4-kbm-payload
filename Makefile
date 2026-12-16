# PS4 Payload Makefile (Scene-Collective/ps4-payload-sdk)
TARGET  := kbm_auto_switcher.bin
PS4SDK  ?= /tmp/ps4-payload-sdk
LIBPS4  := $(PS4SDK)/libPS4

CC      := gcc
OBJCOPY := objcopy

CFLAGS  := -I$(LIBPS4)/include -Os -std=c11 -ffunction-sections -fdata-sections \
           -fno-builtin -nostartfiles -nostdlib -Wall -Wextra -masm=intel \
           -march=btver2 -mtune=btver2 -m64 -mabi=sysv -mcmodel=small -fpie
LFLAGS  := -L$(LIBPS4) -Xlinker -T $(LIBPS4)/linker.x -Wl,--build-id=none -Wl,--gc-sections
LIBS    := -lPS4

all: $(TARGET)

main.o: main.c
	$(CC) -c -o $@ $< $(CFLAGS)

temp.t: main.o
	$(CC) $(LIBPS4)/crt0.s main.o -o $@ $(CFLAGS) $(LFLAGS) $(LIBS)

$(TARGET): temp.t
	$(OBJCOPY) -O binary temp.t $(TARGET)
	rm -f temp.t

clean:
	rm -f main.o temp.t $(TARGET)
