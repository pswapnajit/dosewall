# Codelab programs. source ~/qnx800/qnxsdp-env.sh first.
ARCH ?= x86_64
CC = qcc -Vgcc_nto$(ARCH)
CFLAGS = -O2 -Wall -std=gnu11
all: loop hog budget
%: %.c
	$(CC) $(CFLAGS) -o $@ $<
clean:
	rm -f loop hog budget
