CC      = gcc
CFLAGS  = -O2 -Wall -Wextra $(shell pkg-config --cflags freetype2)
LIBS    = $(shell pkg-config --libs freetype2) -lm -lpthread
TARGET  = red_alert_fb

.PHONY: all clean install

all: $(TARGET)

$(TARGET): red_alert_fb.c
	$(CC) $(CFLAGS) -o $@ $< $(LIBS)

clean:
	rm -f $(TARGET)

install: $(TARGET)
	install -m 755 $(TARGET) /home/pi/red-alert-display/$(TARGET)
