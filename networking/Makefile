CC = gcc
CFLAGS = -std=c99 -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-deprecated-declarations -fno-asm
LDFLAGS = -lcrypto

# Detect the OS and set appropriate flags
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
    # macOS
    HOMEBREW_PREFIX := $(shell brew --prefix openssl 2>/dev/null)
    ifneq ($(HOMEBREW_PREFIX),)
        CFLAGS += -I$(HOMEBREW_PREFIX)/include
        LDFLAGS += -L$(HOMEBREW_PREFIX)/lib
    endif
else
    # Linux (and other Unix-like systems)
    # No special flags needed as libssl-dev installs in standard locations
endif

TARGETS = server client
SOURCES = server.c client.c
HEADERS = sham.h

.PHONY: all clean

all: $(TARGETS)

server: server.c $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

client: client.c $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(TARGETS)
	rm -f *.o
	rm -f *_log.txt
	rm -f received_file

# Test targets for debugging
test-server:
	./server 8080

test-client:
	./client 127.0.0.1 8080 test_input.txt output.txt

test-chat-server:
	./server 8080 --chat

test-chat-client:
	./client 127.0.0.1 8080 --chat

# Create a test file for testing
test-file:
	echo "This is a test file for the networking project." > test_input.txt
	echo "It contains multiple lines to test the file transfer functionality." >> test_input.txt
	echo "The S.H.A.M. protocol should handle this reliably." >> test_input.txt

# Test with packet loss
test-loss:
	./server 8080 0.1 &
	sleep 1
	./client 127.0.0.1 8080 test_input.txt output.txt 0.1

# Enable logging
test-log:
	RUDP_LOG=1 ./server 8080 &
	sleep 1
	RUDP_LOG=1 ./client 127.0.0.1 8080 test_input.txt output.txt

help:
	@echo "Available targets:"
	@echo "  all          - Build both server and client"
	@echo "  server       - Build server only"
	@echo "  client       - Build client only"
	@echo "  clean        - Remove all built files and logs"
	@echo "  test-file    - Create a test input file"
	@echo "  test-server  - Run server on port 8080"
	@echo "  test-client  - Run client connecting to localhost:8080"
	@echo "  test-chat-*  - Run in chat mode"
	@echo "  test-loss    - Test with 10% packet loss"
	@echo "  test-log     - Test with logging enabled"
	@echo "  help         - Show this help message"
