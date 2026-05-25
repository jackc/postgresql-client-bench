BIN ?= $(CURDIR)/../bin
CFLAGS  := -O3 -march=native -flto -Wall -Wextra -std=c11 -I$(shell pg_config --includedir)
LDFLAGS := -O3 -flto -L$(shell pg_config --libdir)
LDLIBS  := -lpq -lm

.PHONY: all clean

all: $(BIN)/libpq-bench

$(BIN)/libpq-bench: libpq-bench.c common.c common.h | $(BIN)
	cc $(CFLAGS) -o $@ libpq-bench.c common.c $(LDFLAGS) $(LDLIBS)

$(BIN):
	mkdir -p $(BIN)

clean:
	rm -f $(BIN)/libpq-bench
