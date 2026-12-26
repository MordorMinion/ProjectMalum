/* Plays numbers on the headset that pretend.c has, and records its microphone, through Apple's sound system: headset [SECONDS]
 * ["NAME"]. /tmp/usb2.pcm then has to count up without a gap, and the recording is a tone of 1000 Hz. It says what it found.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

enum { MOST = 48000 * 60 };
static float *heard;
static unsigned heard_count, sent;

static OSStatus play(AudioObjectID d, const AudioTimeStamp *now, const AudioBufferList *in,
                     const AudioTimeStamp *in_time, AudioBufferList *out, const AudioTimeStamp *out_time,
                     void *context) {
    float *to = out->mBuffers[0].mData;
    for (unsigned i = 0; i < out->mBuffers[0].mDataByteSize / 8u; i++, sent++)
        to[2 * i] = (float)(int16_t)sent / 32768.0f, to[2 * i + 1] = (float)(int16_t)~sent / 32768.0f;
    return 0;
}
static OSStatus record(AudioObjectID d, const AudioTimeStamp *now, const AudioBufferList *in,
                       const AudioTimeStamp *in_time, AudioBufferList *out, const AudioTimeStamp *out_time,
                       void *context) {
    const float *from = in->mBuffers[0].mData;
    for (unsigned i = 0; i < in->mBuffers[0].mDataByteSize / 4u && heard_count < MOST; i++)
        heard[heard_count++] = from[i];
    return 0;
}

static AudioObjectID find(CFStringRef name, AudioObjectPropertyScope scope) {
    AudioObjectID all[64];
    UInt32 size = sizeof all;
    const AudioObjectPropertyAddress list = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                             0};
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &list, 0, NULL, &size, all);
    for (unsigned i = 0; i < size / sizeof *all; i++) {
        CFStringRef have = NULL;
        UInt32 n = sizeof have, streams = 0;
        const AudioObjectPropertyAddress called = {kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                                   0},
                                         s = {kAudioDevicePropertyStreams, scope, 0};
        AudioObjectGetPropertyData(all[i], &called, 0, NULL, &n, &have);
        AudioObjectGetPropertyDataSize(all[i], &s, 0, NULL, &streams);
        if (have && CFEqual(have, name) && streams) return all[i];
    }
    return 0;
}

int main(int argc, char **argv) {
    const int seconds = argc > 1 ? atoi(argv[1]) : 5;
    CFStringRef name =
        CFStringCreateWithCString(NULL, argc > 2 ? argv[2] : "Pretended Headset", kCFStringEncodingUTF8);
    const AudioObjectID speaker = find(name, kAudioObjectPropertyScopeOutput),
                        microphone = find(name, kAudioObjectPropertyScopeInput);
    if (!speaker || !microphone) return puts("FAIL no headset"), 1;
    heard = calloc(MOST, sizeof *heard);
    AudioDeviceIOProcID p = NULL, r = NULL;
    OSStatus a = AudioDeviceCreateIOProcID(speaker, play, NULL, &p),
             b = AudioDeviceCreateIOProcID(microphone, record, NULL, &r);
    a = a ?: AudioDeviceStart(speaker, p), b = b ?: AudioDeviceStart(microphone, r);
    sleep((unsigned)seconds);
    AudioDeviceStop(speaker, p), AudioDeviceStop(microphone, r);
    printf("started %d %d; played %u, recorded %u samples\n", (int)a, (int)b, sent, heard_count);
    sleep(2);
    FILE *f = fopen("/tmp/usb2.pcm", "rb");
    static int16_t got[MOST][2];
    const size_t n = f ? fread(got, 4, MOST, f) : 0;
    unsigned steps = 0, jumps = 0, sides = 0, sound = 0;
    for (size_t i = 1; i < n; i++) {
        if (!got[i][0] && !got[i][1]) continue; /* silence before and after */
        sound++;
        const uint16_t step = (uint16_t)(got[i][0] - got[i - 1][0]);
        steps += step == 1, jumps += step != 1, sides += (int16_t)~got[i][0] == got[i][1];
    }
    printf("the device got %zu samples, %u with sound: %u in order, %u jumps, both sides right %u times\n", n,
           sound, steps, jumps, sides);
    unsigned good = 0, tone = 0;
    for (unsigned i = 48; i < heard_count; i++)
        if (heard[i] != 0 || heard[i - 48] != 0)
            tone++, good += fabsf(heard[i] - heard[i - 48]) < 1.5f / 32768.0f;
    printf("the microphone: %u samples of the tone, %u as 1 ms before\n", tone, good);
    const unsigned enough = (unsigned)seconds * 48000u * 8u / 10u;
    const bool played = !a && steps > enough && jumps < 5 && sides + 5 > sound;
    if (!b && heard_count > enough &&
        !tone) { /* a program started by ssh has no permission for microphones */
        puts(played ? "playing: good; the microphone was not checked, macOS only gave silence" : "BAD");
        return !played;
    }
    const bool ok = played && !b && good + 200 > tone && tone > enough;
    puts(ok ? "all good" : "BAD");
    return !ok;
}
