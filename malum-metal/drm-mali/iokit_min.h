/* The part of IOKit that the Mali client uses, because the Zig toolchain has no IOKit header. The declarations and values are
 * those of Apple's public IOKitLib.h, IOReturn.h and IOTypes.h; libIOKit.tbd lists the same functions for the linker. */
#ifndef MALUM_IOKIT_MIN_H
#define MALUM_IOKIT_MIN_H

#include <mach/mach.h>
#include <stddef.h>
#include <stdint.h>

typedef mach_port_t io_object_t, io_service_t, io_connect_t;

io_service_t IOServiceGetMatchingService(mach_port_t main_port,
                                         const void *matching); /* consumes `matching` */
void *IOServiceMatching(const char *name);
kern_return_t IOServiceOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
kern_return_t IOServiceClose(io_connect_t connect);
kern_return_t IOObjectRelease(io_object_t object);
kern_return_t IOConnectCallStructMethod(mach_port_t connection, uint32_t selector, const void *input,
                                        size_t input_size, void *output, size_t *output_size);
kern_return_t IOConnectMapMemory64(io_connect_t connect, uint32_t type, task_port_t task,
                                   mach_vm_address_t *address, mach_vm_size_t *size, uint32_t options);
kern_return_t IOConnectUnmapMemory64(io_connect_t connect, uint32_t type, task_port_t task,
                                     mach_vm_address_t address);

enum { kIOMapAnywhere = 1, kIOMapCopybackCache = 0x300, kIOMapWriteCombineCache = 0x400 };
#define kIOReturnNoMemory ((kern_return_t)0xe00002bd)
#define kIOReturnNotPrivileged ((kern_return_t)0xe00002c1)
#define kIOReturnBadArgument ((kern_return_t)0xe00002c2)
#define kIOReturnBusy ((kern_return_t)0xe00002d5)
#define kIOReturnNotFound ((kern_return_t)0xe00002f0)

#endif
