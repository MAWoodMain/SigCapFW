CC := gcc
CFLAGS := -Wall -Wextra -Werror -O2 -std=c11 -I../main
LDFLAGS := -lm

all: test_proto
	./test_proto

test_proto: test_proto.c ../main/ads8681w_proto.c ../main/ads8681w_proto.h ../main/sigcap_board.h
	$(CC) $(CFLAGS) test_proto.c ../main/ads8681w_proto.c -o test_proto $(LDFLAGS)

clean:
	rm -f test_proto
