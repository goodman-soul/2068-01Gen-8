CC      ?= cc
CFLAGS  ?= -std=c11 -Wall -Wextra -O2 -g
LDFLAGS ?=

TARGET  = example
OBJS    = event_bus.o example.o

.PHONY: all clean run

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

%.o: %.c event_bus.h
	$(CC) $(CFLAGS) -c -o $@ $<

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET)
