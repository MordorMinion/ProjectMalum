/* regid: does Metal find the device again by its registry ID?
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
extern id MTLCopyDeviceForRegistryID(uint64_t);
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        if (!d) {
            printf("FAIL no device\n");
            return 1;
        }
        printf("device %p registryID %llx\n", d, d.registryID);
        for (id<MTLDevice> x in MTLCopyAllDevices())
            printf("all: %p %llx %s\n", x, x.registryID, x.name.UTF8String);
        io_iterator_t it = 0;
        io_service_t s;
        IOServiceGetMatchingServices(0, IOServiceMatching("IOAccelerator"), &it);
        while ((s = IOIteratorNext(it))) {
            io_name_t n;
            uint64_t e = 0;
            IOObjectGetClass(s, n);
            IORegistryEntryGetRegistryEntryID(s, &e);
            printf("service %s %llx\n", n, e);
        }
        id f = MTLCopyDeviceForRegistryID(d.registryID);
        printf("found again: %p\n%s\n", f, f == d ? "all good" : "FAIL not the same device");
        return f != d;
    }
}
