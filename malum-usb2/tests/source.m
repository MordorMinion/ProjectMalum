/* Reads the source of data that pretend.c has, as programs read cameras: source [SECONDS]. Each packet tells the frame and the
 * eighth that it was sent in, and that has to be what macOS asked for. It says what it found. For root.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#import <Foundation/Foundation.h>
#import <IOUSBHost/IOUSBHost.h>
#include <stdlib.h>

enum { REQUESTS = 6, FRAMES = 8, PACKETS = FRAMES * 8, SIZE = 3072 };
static unsigned good, shorter, wrong_time, wrong_data, other;
static uint64_t bytes;

static void look(const IOUSBHostIsochronousTransaction *t, const uint8_t *data, uint64_t frame) {
    for (unsigned i = 0; i < PACKETS; i++, t++, data += SIZE) {
        const uint64_t place = frame * 8u + i, *words = (const uint64_t *)(const void *)data;
        if (t->status != kIOReturnSuccess && t->status != kIOReturnUnderrun) {
            if (!other++) printf("status 0x%x at packet %u, %u bytes\n", t->status, good, t->completeCount);
            continue;
        }
        shorter += t->completeCount != SIZE - place % 100u * 8u;
        wrong_time += (words[0] & 0xffffffffffffu) != place;
        unsigned bad = 0;
        for (uint64_t k = 0; k < t->completeCount / 8u; k++)
            bad += words[k] != words[0] + (k << 48);
        wrong_data += bad != 0;
        good++, bytes += t->completeCount;
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 5;
        CFMutableDictionaryRef match = [IOUSBHostInterface createMatchingDictionaryWithVendorID:@0x1209
                                                                                      productID:@5
                                                                                      bcdDevice:nil
                                                                                interfaceNumber:@0
                                                                             configurationValue:@1
                                                                                 interfaceClass:nil
                                                                              interfaceSubclass:nil
                                                                              interfaceProtocol:nil
                                                                                          speed:nil
                                                                                 productIDArray:nil];
        const io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, match);
        if (!service) return puts("FAIL no source"), 1;
        NSError *e = nil;
        dispatch_queue_t queue = dispatch_queue_create("source", NULL);
        IOUSBHostInterface *interface =
            [[IOUSBHostInterface alloc] initWithIOService:service
                                                  options:IOUSBHostObjectInitOptionsNone
                                                    queue:queue
                                                    error:&e
                                          interestHandler:nil];
        if (!interface || ![interface selectAlternateSetting:1 error:&e])
            return printf("FAIL open: %s\n", e.localizedDescription.UTF8String), 1;
        IOUSBHostPipe *pipe = [interface copyPipeWithAddress:0x81 error:&e];
        if (!pipe) return printf("FAIL pipe: %s\n", e.localizedDescription.UTF8String), 1;
        __block uint64_t next = [interface frameNumberWithTime:NULL] + 12;
        __block unsigned refused = 0, on_the_way = 0;
        __block bool stop = false;
        dispatch_semaphore_t end = dispatch_semaphore_create(0);
        for (unsigned r = 0; r < REQUESTS; r++) {
            NSMutableData *data = [interface ioDataWithCapacity:PACKETS * SIZE error:&e];
            IOUSBHostIsochronousTransaction *list = calloc(PACKETS, sizeof *list);
            __block void (^again)(void) = nil;
            again = ^{
              const uint64_t frame = next;
              next += FRAMES;
              for (unsigned i = 0; i < PACKETS; i++)
                  list[i] = (IOUSBHostIsochronousTransaction){.requestCount = SIZE, .offset = i * SIZE};
              NSError *why = nil;
              const BOOL ok =
                  [pipe enqueueIORequestWithData:data
                                 transactionList:list
                            transactionListCount:PACKETS
                                firstFrameNumber:frame
                                         options:IOUSBHostIsochronousTransferOptionsNone
                                           error:&why
                               completionHandler:^(IOReturn status, IOUSBHostIsochronousTransaction *t) {
                                 on_the_way--;
                                 look(t, data.bytes, frame);
                                 if (!stop) again();
                                 if (!on_the_way) /* also when it was pulled out */
                                     dispatch_semaphore_signal(end);
                               }];
              if (ok)
                  on_the_way++;
              else if (!refused++)
                  printf("refused: %s\n", why.localizedDescription.UTF8String);
            };
            dispatch_sync(queue, again);
        }
        sleep(seconds);
        dispatch_sync(queue, ^{
          stop = true;
        });
        const long hung = dispatch_semaphore_wait(end, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
        printf("%u packets, %.1f MB/s; %u with an error, %u requests refused; wrong length "
               "%u, time %u, data %u%s\n",
               good, (double)bytes / seconds / 1e6, other, refused, shorter, wrong_time, wrong_data,
               hung ? "; does not end" : "");
        const bool ok = good > seconds * 8000u * 9u / 10u && !other && !refused && !shorter && !wrong_time &&
                        !wrong_data && !hung;
        puts(ok ? "all good" : "BAD");
        return !ok;
    }
}
