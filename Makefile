CC?=cc
CFLAGS?=-O2
CFLAGS+=-Wall -Wextra
all: pi-display
pi-display: pi_display.c pi_alarms.h oled_fonts.h
	$(CC) $(CFLAGS) -o pi-display pi_display.c
clean:
	rm -f pi-display
.PHONY: all clean
