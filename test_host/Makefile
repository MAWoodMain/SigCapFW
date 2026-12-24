CC := gcc
CFLAGS := -Wall -Wextra -Werror -O2 -std=c11 -I../main
LDFLAGS := -lm

all: test_proto test_meter test_gaps test_recovery
	./test_proto
	./test_meter
	./test_gaps
	./test_recovery

test_proto: test_proto.c ../main/ads8681w_proto.c ../main/ads8681w_proto.h ../main/sigcap_board.h
	$(CC) $(CFLAGS) test_proto.c ../main/ads8681w_proto.c -o test_proto $(LDFLAGS)

test_meter: test_meter.c ../main/sigcap_meter.c ../main/sigcap_meter.h
	$(CC) $(CFLAGS) test_meter.c ../main/sigcap_meter.c -o test_meter $(LDFLAGS)

test_gaps: test_gaps.c ../main/sigcap_gaps.h
	$(CC) $(CFLAGS) test_gaps.c -o test_gaps

clean:
	rm -f test_proto test_meter test_gaps test_recovery

test_recovery: test_recovery.c ../main/sigcap_recovery.h ../main/sigcap_version.h
	$(CC) $(CFLAGS) test_recovery.c -o test_recovery
