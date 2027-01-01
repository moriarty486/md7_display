# Host tests: no ESP-IDF or hardware needed.  Run with `make -C test/host`.
# Needs md7_protocol checked out next to this repo.
CFLAGS = -std=c11 -O1 -g -Wall -Wextra -Werror \
         -fsanitize=address,undefined -fno-omit-frame-pointer \
         -I../../main/modes -I../../../md7_protocol/include

MIRROR = ../../main/mirror/screen_tile.c ../../main/mirror/screen_msg.c \
         ../../main/mirror/screen_stream.c ../../main/mirror/screen_text.c \
         ../../main/mirror/screen_draw.c
MIRROR_H = $(MIRROR:.c=.h) ../../../md7_protocol/include/md7_protocol.h

test: build/test_looper_swing build/test_midi_in_map build/test_midi_echo build/test_host_req build/test_midi_clock_map build/test_power_in_msg build/test_relay build/test_screen
	./build/test_looper_swing
	./build/test_midi_in_map
	./build/test_midi_echo
	./build/test_host_req
	./build/test_midi_clock_map
	./build/test_power_in_msg
	./build/test_relay
	./build/test_screen

build/test_screen: test_screen.c $(MIRROR) $(MIRROR_H)
	mkdir -p build
	$(CC) $(CFLAGS) -I../../main -o $@ test_screen.c $(MIRROR)

# What the mirror costs, on the screen captures in docs/ (needs python3):
# bytes and time per whole redraw and per change, and a simulation of the
# A -> C UART for the wait it adds to a key's note.
bench: build/bench_screen
	python3 png_to_rgb565.py build/frames ../../docs/*.png
	./build/bench_screen build/frames

build/bench_screen: bench_screen.c $(MIRROR) $(MIRROR_H)
	mkdir -p build
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -I../../main \
		-I../../../md7_protocol/include -o $@ bench_screen.c $(MIRROR) -lm

build/test_host_req: test_host_req.c ../../main/modes/host_req.c ../../main/modes/host_req.h ../../../md7_protocol/include/md7_protocol.h
	mkdir -p build
	$(CC) $(CFLAGS) -I../../main -o $@ test_host_req.c ../../main/modes/host_req.c

build/test_midi_echo: test_midi_echo.c ../../main/modes/midi_echo.c ../../main/modes/midi_in_map.c ../../main/modes/midi_echo.h ../../main/modes/midi_in_map.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_midi_echo.c ../../main/modes/midi_echo.c ../../main/modes/midi_in_map.c

build/test_midi_in_map: test_midi_in_map.c ../../main/modes/midi_in_map.c ../../main/modes/midi_in_map.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_midi_in_map.c ../../main/modes/midi_in_map.c

build/test_looper_swing: test_looper_swing.c ../../main/modes/looper_swing.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_looper_swing.c

build/test_midi_clock_map: test_midi_clock_map.c ../../main/modes/midi_clock_map.c ../../main/modes/midi_clock_map.h ../../../md7_protocol/include/md7_protocol.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_midi_clock_map.c ../../main/modes/midi_clock_map.c

build/test_power_in_msg: test_power_in_msg.c ../../main/modes/power_in_msg.c ../../main/modes/power_in_msg.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_power_in_msg.c ../../main/modes/power_in_msg.c

build/test_relay: test_relay.c ../../../md7_protocol/include/md7_relay.h ../../../md7_protocol/include/md7_protocol.h
	mkdir -p build
	$(CC) $(CFLAGS) -o $@ test_relay.c

clean:
	rm -rf build

.PHONY: test bench clean
