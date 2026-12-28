CC      := gcc
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -D_POSIX_C_SOURCE=200809L -I/usr/include/SDL2
LDFLAGS := -lSDL2 -lGL -lm -lpthread

SRCS := src/main.c src/fft.c src/colormap.c src/source.c src/font.c src/render.c src/cli.c src/selftest.c
OBJS := $(SRCS:.c=.o)
TARGET := glfall

.PHONY: all clean test dist

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

src/%.o: src/%.c src/glfall.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(TARGET)
	./$(TARGET) --self-test

clean:
	rm -f $(OBJS) $(TARGET)

# Source tarball: no binary, no object files.
DIST_TGZ := /workspace/lyna/glfall-src.tar.gz

dist: clean
	tar -C /workspace/lyna -czf $(DIST_TGZ) \
		--exclude='glfall/glfall' --exclude='*.o' --exclude='glfall/*.o' \
		glfall
