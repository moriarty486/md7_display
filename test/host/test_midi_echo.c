#include <assert.h>
#include <stdio.h>

#include "midi_echo.h"

static midi_state_t some_state(void)
{
    midi_state_t s = { .patch = 130 };
    for (int i = 0; i < MIDI_CC_PARAM_COUNT; i++) s.value[i] = (int16_t)i;
    return s;
}

static void test_nothing_changed(void)
{
    midi_state_t now = some_state(), heard = now;
    midi_report_t r;
    assert(!midi_echo_next(&heard, &now, &r));
}

static void test_one_change(void)
{
    midi_state_t now = some_state(), heard = now;
    now.value[1] = 100;
    midi_report_t r;
    assert(midi_echo_next(&heard, &now, &r));
    assert(!r.is_patch && r.cc == MIDI_CC_PARAMS[1].cc && r.value == 100);
    assert(!midi_echo_next(&heard, &now, &r));
}

static void test_state_request_sends_everything_once(void)
{
    midi_state_t now = some_state(), heard = now;
    midi_echo_forget(&heard);
    midi_report_t r;
    assert(midi_echo_next(&heard, &now, &r));
    assert(r.is_patch && r.patch == 130);
    for (int i = 0; i < MIDI_CC_PARAM_COUNT; i++) {
        assert(midi_echo_next(&heard, &now, &r));
        assert(!r.is_patch && r.cc == MIDI_CC_PARAMS[i].cc && r.value == i);
    }
    assert(!midi_echo_next(&heard, &now, &r));
}

int main(void)
{
    test_nothing_changed();
    test_one_change();
    test_state_request_sends_everything_once();
    puts("midi_echo: ok");
    return 0;
}
