#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "md7_protocol.h"
#include "midi_in_map.h"

static uint8_t s_bank;

static midi_action_t map3(uint8_t status, uint8_t d1, uint8_t d2)
{
    const uint8_t msg[3] = { status, d1, d2 };
    return midi_in_map(msg, 3, 1, &s_bank);
}

static void expect(midi_action_t a, midi_act_t act, int note, int param, int value)
{
    assert(a.act == act);
    assert(a.note == note);
    assert(a.param == param);
    assert(a.value == value);
}

static void test_notes(void)
{
    expect(map3(0x90, 60, 100), MIDI_ACT_NOTE_ON, 60, 0, 100);
    expect(map3(0x80, 60, 40), MIDI_ACT_NOTE_OFF, 60, 0, 0);
    expect(map3(0x90, 60, 0), MIDI_ACT_NOTE_OFF, 60, 0, 0);
}

static void test_bend_and_sustain(void)
{
    expect(map3(0xE0, 0, 64), MIDI_ACT_BEND, 0, 0, 8192);
    expect(map3(0xE0, 0, 0), MIDI_ACT_BEND, 0, 0, 0);
    expect(map3(0xE0, 127, 127), MIDI_ACT_BEND, 0, 0, 16383);
    expect(map3(0xB0, 64, 63), MIDI_ACT_SUSTAIN, 0, 0, 0);
    expect(map3(0xB0, 64, 64), MIDI_ACT_SUSTAIN, 0, 0, 1);
}

static void test_sound_params(void)
{
    static const int map[][2] = {
        { 1, PARAM_FILTER_MOD },    { 74, PARAM_FILTER_CUTOFF },
        { 71, PARAM_FILTER_RES },   { 102, PARAM_FILTER_ENV },
        { 103, PARAM_FILTER_KBD },  { 104, PARAM_FILTER_TYPE },
        { 77, PARAM_VIBRATO },      { 73, PARAM_ADSR_ATTACK },
        { 75, PARAM_ADSR_DECAY },   { 79, PARAM_ADSR_SUSTAIN },
        { 72, PARAM_ADSR_RELEASE },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        expect(map3(0xB0, (uint8_t)map[i][0], 99), MIDI_ACT_PARAM, 0, map[i][1], 99);
    }
    expect(map3(0xB0, 9, 99), MIDI_ACT_NONE, 0, 0, 0);
}

static midi_action_t pad3(uint8_t status, uint8_t d1, uint8_t d2);

static void test_part_mix(void)
{
    expect(map3(0xB0, 7, 99), MIDI_ACT_PART, 0, PARAM_PART_VOLUME, 99);
    expect(map3(0xB0, 11, 0), MIDI_ACT_PART, 0, PARAM_PART_EXPRESSION, 0);
    expect(map3(0xB0, 10, 127), MIDI_ACT_PART, 0, PARAM_PART_PAN, 127);
    /* Other channels and out-of-range data do nothing. */
    assert(midi_in_map((const uint8_t[]){ 0xB1, 7, 99 }, 3, 1, &s_bank).act == MIDI_ACT_NONE);
    assert(map3(0xB0, 7, 128).act == MIDI_ACT_NONE);
    assert(midi_in_map((const uint8_t[]){ 0xB0, 7 }, 2, 1, &s_bank).act == MIDI_ACT_NONE);
    /* The part mix ids line up with their neutral values. */
    assert(midi_part_index(PARAM_PART_VOLUME) == 0);
    assert(midi_part_index(PARAM_PART_EXPRESSION) == 1);
    assert(midi_part_index(PARAM_PART_PAN) == 2);
    assert(midi_part_index(PARAM_FILTER_CUTOFF) == -1);
    assert(midi_part_neutral(0) == 127 && midi_part_neutral(1) == 127);
    assert(midi_part_neutral(2) == 64 && midi_part_neutral(3) == 0);
    /* Beat & Sampler ignores them. */
    assert(pad3(0xB0, 7, 99).act == MIDI_ACT_NONE);
}

static void test_channel_mode(void)
{
    assert(map3(0xB0, 120, 0).act == MIDI_ACT_ALL_NOTES_OFF);
    assert(map3(0xB0, 123, 0).act == MIDI_ACT_ALL_NOTES_OFF);
    assert(map3(0xB0, 121, 0).act == MIDI_ACT_RESET_CONTROLLERS);
    assert(map3(0xB0, 119, 0).act == MIDI_ACT_STATE_REQUEST);
}

static void test_patch_select(void)
{
    const uint8_t pc[2] = { 0xC0, 5 };
    s_bank = 0;
    expect(midi_in_map(pc, 2, 1, &s_bank), MIDI_ACT_PATCH, 0, 0, 5);
    assert(map3(0xB0, 0, 1).act == MIDI_ACT_NONE);
    expect(midi_in_map(pc, 2, 1, &s_bank), MIDI_ACT_PATCH, 0, 0, 133);
    map3(0xB0, 32, 9);                       /* Bank LSB is ignored */
    expect(midi_in_map(pc, 2, 1, &s_bank), MIDI_ACT_PATCH, 0, 0, 133);

    const uint8_t last[2] = { 0xC0, 103 }, past[2] = { 0xC0, 104 };
    map3(0xB0, 0, 2);
    expect(midi_in_map(last, 2, 1, &s_bank), MIDI_ACT_PATCH, 0, 0, 359);
    assert(midi_in_map(past, 2, 1, &s_bank).act == MIDI_ACT_NONE);
    map3(0xB0, 0, 127);
    assert(midi_in_map(pc, 2, 1, &s_bank).act == MIDI_ACT_NONE);
}

static void test_channel_filter(void)
{
    const uint8_t on_ch10[3] = { 0x99, 60, 100 };
    assert(midi_in_map(on_ch10, 3, 10, &s_bank).act == MIDI_ACT_NOTE_ON);
    assert(midi_in_map(on_ch10, 3, 1, &s_bank).act == MIDI_ACT_NONE);
    s_bank = 0;
    const uint8_t bank_ch2[3] = { 0xB1, 0, 2 };
    midi_in_map(bank_ch2, 3, 1, &s_bank);
    assert(s_bank == 0);
}

static void test_hostile_input(void)
{
    assert(midi_in_map(NULL, 3, 1, &s_bank).act == MIDI_ACT_NONE);
    assert(map3(0xF8, 0, 0).act == MIDI_ACT_NONE);   /* real-time */
    assert(map3(0x40, 60, 100).act == MIDI_ACT_NONE); /* no status byte */
    assert(map3(0x90, 200, 100).act == MIDI_ACT_NONE);
    assert(map3(0x90, 60, 200).act == MIDI_ACT_NONE);

    /* Every short message, each in an exact-size buffer so ASan sees any
     * read past the end. */
    for (int len = 0; len <= 3; len++) {
        for (long n = 0; n < 200000; n++) {
            uint8_t *msg = malloc(len ? (size_t)len : 1);
            for (int i = 0; i < len; i++) msg[i] = (uint8_t)rand();
            midi_action_t a = midi_in_map(msg, (size_t)len, 1, &s_bank);
            assert(a.note < 128);
            if (a.act == MIDI_ACT_PATCH) assert(a.value < MIDI_IN_PATCH_COUNT);
            if (a.act == MIDI_ACT_PARAM || a.act == MIDI_ACT_PART) assert(a.value < 128);
            if (a.act == MIDI_ACT_PART) assert(midi_part_index(a.param) >= 0);
            if (a.act == MIDI_ACT_BEND) assert(a.value < 16384);
            free(msg);
        }
    }
}

static midi_action_t pad3(uint8_t status, uint8_t d1, uint8_t d2)
{
    const uint8_t msg[3] = { status, d1, d2 };
    return midi_in_map_pads(msg, 3, 1);
}

static void test_pads(void)
{
    expect(pad3(0x90, 60, 100), MIDI_ACT_NOTE_ON, 60, 0, 100);
    expect(pad3(0x90, 72, 1), MIDI_ACT_NOTE_ON, 72, 0, 1);
    expect(pad3(0x80, 66, 0), MIDI_ACT_NOTE_OFF, 66, 0, 0);
    expect(pad3(0x90, 66, 0), MIDI_ACT_NOTE_OFF, 66, 0, 0);
    /* Outside the 13 pads: nothing, so no stray voice or Free Play note. */
    assert(pad3(0x90, 59, 100).act == MIDI_ACT_NONE);
    assert(pad3(0x90, 73, 100).act == MIDI_ACT_NONE);
    assert(pad3(0x80, 59, 0).act == MIDI_ACT_NONE);
    assert(pad3(0x90, 0, 100).act == MIDI_ACT_NONE);
    assert(pad3(0x90, 127, 100).act == MIDI_ACT_NONE);
    /* Free Play controls do nothing on the pads. */
    assert(pad3(0xE0, 0, 0).act == MIDI_ACT_NONE);
    assert(pad3(0xB0, 74, 99).act == MIDI_ACT_NONE);
    assert(pad3(0xB0, 64, 127).act == MIDI_ACT_NONE);
    assert(pad3(0xB0, 119, 0).act == MIDI_ACT_NONE);
    assert(pad3(0xB0, 121, 0).act == MIDI_ACT_NONE);
    const uint8_t pc[2] = { 0xC0, 5 };
    assert(midi_in_map_pads(pc, 2, 1).act == MIDI_ACT_NONE);
    assert(pad3(0xB0, 120, 0).act == MIDI_ACT_ALL_NOTES_OFF);
    assert(pad3(0xB0, 123, 0).act == MIDI_ACT_ALL_NOTES_OFF);
    /* Channel filter and hostile input. */
    const uint8_t ch2[3] = { 0x91, 60, 100 };
    assert(midi_in_map_pads(ch2, 3, 1).act == MIDI_ACT_NONE);
    assert(midi_in_map_pads(NULL, 3, 1).act == MIDI_ACT_NONE);
    assert(pad3(0xF8, 0, 0).act == MIDI_ACT_NONE);
    for (int len = 0; len <= 3; len++) {
        for (long n = 0; n < 200000; n++) {
            uint8_t *msg = malloc(len ? (size_t)len : 1);
            for (int i = 0; i < len; i++) msg[i] = (uint8_t)rand();
            midi_action_t a = midi_in_map_pads(msg, (size_t)len, 1);
            if (a.act == MIDI_ACT_NOTE_ON || a.act == MIDI_ACT_NOTE_OFF) {
                assert(a.note >= 60 && a.note <= 72);
            } else {
                assert(a.act == MIDI_ACT_NONE || a.act == MIDI_ACT_ALL_NOTES_OFF);
            }
            free(msg);
        }
    }
}

int main(void)
{
    test_notes();
    test_bend_and_sustain();
    test_sound_params();
    test_part_mix();
    test_channel_mode();
    test_patch_select();
    test_channel_filter();
    test_hostile_input();
    test_pads();
    puts("midi_in_map: all tests passed");
    return 0;
}
