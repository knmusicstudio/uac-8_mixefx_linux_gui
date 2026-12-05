CC := gcc
CFLAGS  := -O2 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0 epoxy gl alsa)
LDFLAGS := $(shell pkg-config --libs gtk+-3.0 epoxy gl alsa) -lpthread -lm

TARGET  := uac8-mixefx
SRCS    := main.c uac8_gl.c
OBJS    := $(SRCS:.c=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c uac8_proto.h uac8_gl.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
