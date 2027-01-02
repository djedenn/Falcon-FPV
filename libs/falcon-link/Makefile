CC ?= gcc
AR ?= ar
CFLAGS ?= -O3
SAN_FLAGS ?=
WARN_FLAGS := -std=c11 -Wall -Wextra -Werror -Iinclude -pthread

LIB_SRCS := src/crc16.c src/rs_gf256.c src/falcon_link.c
LIB_OBJS := $(LIB_SRCS:.c=.o)
LIB_A    := libfalcon_link.a
TEST_BIN := test_falcon_link
FUZZ_BIN := test_falcon_link_fuzz

.PHONY: all test clean

all: $(LIB_A)

%.o: %.c include/falcon_link.h
	$(CC) $(WARN_FLAGS) $(CFLAGS) $(SAN_FLAGS) -c $< -o $@

$(LIB_A): $(LIB_OBJS)
	$(AR) rcs $@ $^

$(TEST_BIN): tests/test_falcon_link.c $(LIB_A)
	$(CC) $(WARN_FLAGS) $(CFLAGS) $(SAN_FLAGS) tests/test_falcon_link.c $(LIB_A) -o $@

# The fuzz suite compiles the library sources directly so sanitizer builds instrument them.
$(FUZZ_BIN): tests/test_falcon_link_fuzz.c $(LIB_SRCS) include/falcon_link.h
	$(CC) $(WARN_FLAGS) $(CFLAGS) $(SAN_FLAGS) tests/test_falcon_link_fuzz.c $(LIB_SRCS) -o $@

test: $(TEST_BIN) $(FUZZ_BIN)
	./$(TEST_BIN)
	./$(FUZZ_BIN)

clean:
	rm -f $(LIB_OBJS) $(LIB_A) $(TEST_BIN) $(FUZZ_BIN)
