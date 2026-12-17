# Host tests: no ESP-IDF or hardware needed.  Run with `make -C test/host`.
# Needs md7_protocol checked out next to this repo.
CFLAGS = -std=c11 -O1 -g -Wall -Wextra -Werror \
         -fsanitize=address,undefined -fno-omit-frame-pointer \
         -I../../main/modes -I../../../md7_protocol/include

test: build/test_midi_in_map build/test_midi_echo build/test_host_req build/test_midi_clock_map
	./build/test_midi_in_map
	./build/test_midi_echo
	./build/test_host_req
	./build/test_midi_clock_map

build/test_host_req: test_host_req.c ../../main/modes/host_req.c ../../main/modes/host_req.h ../../../md7_protocol/include/md7_protocol.h
	mkdir -p build
	$(CC) $(CFLAGS) -I../../main -o $@ test_host_req.c ../../main/modes/host_req.c

build/test_midi_echo: test_midi_echo.c ../../main/modes/midi_echo.c ../../main/modes/midi_in_map.c ../../main/modes/midi_echo.h ../../main/modes/midi_in_map.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_midi_echo.c ../../main/modes/midi_echo.c ../../main/modes/midi_in_map.c

build/test_midi_in_map: test_midi_in_map.c ../../main/modes/midi_in_map.c ../../main/modes/midi_in_map.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_midi_in_map.c ../../main/modes/midi_in_map.c

build/test_midi_clock_map: test_midi_clock_map.c ../../main/modes/midi_clock_map.c ../../main/modes/midi_clock_map.h ../../../md7_protocol/include/md7_protocol.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_midi_clock_map.c ../../main/modes/midi_clock_map.c

clean:
	rm -rf build

.PHONY: test clean
