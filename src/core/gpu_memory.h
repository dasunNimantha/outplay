#pragma once
/* Uncached GPU memory from the dma-heap, which the GPU can draw from without a copy: written once by
   the CPU, read only by the GPU. Linux's <linux/dma-heap.h>, which the webOS SDK lacks. */
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define GPU_MEMORY_HEAP "/dev/dma_heap/gpu_system-uncached"

struct gpu_memory_allocation {
    uint64_t length;
    uint32_t fd, fd_flags;
    uint64_t heap_flags;
};
#define GPU_MEMORY_ALLOCATE _IOWR('H', 0x0, struct gpu_memory_allocation)

/* A dma-buf fd of `bytes`, or -1 (errno set). */
static inline int gpu_memory_allocate(size_t bytes) {
    int heap = open(GPU_MEMORY_HEAP, O_RDWR | O_CLOEXEC);
    if (heap < 0) return -1;
    struct gpu_memory_allocation allocation = {.length = bytes, .fd_flags = O_RDWR | O_CLOEXEC};
    int allocated = ioctl(heap, GPU_MEMORY_ALLOCATE, &allocation);
    int saved_errno = errno;
    close(heap);
    errno = saved_errno;
    return allocated < 0 ? -1 : (int)allocation.fd;
}
