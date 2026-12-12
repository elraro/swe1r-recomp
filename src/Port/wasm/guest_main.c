/* Start-up of the wasm32 game. The native side passes its working directory (the game
 * directory) as SWR_HOST_CWD; wasi-libc starts in "/", so move there before main. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "swr_data_addr.h"

extern unsigned char __global_base; /* wasm-ld: where the data starts */

__attribute__((constructor)) static void guest_enter_host_cwd(void)
{
    const char* cwd = getenv("SWR_HOST_CWD");
    if (cwd && *cwd) chdir(cwd);
}

/* No guest pointer may look like a retail data address (see -z stack-size in CMakeLists.txt). */
__attribute__((constructor)) static void guest_check_layout(void)
{
    volatile int local = 0;
    void* heap = malloc(16);
    uintptr_t lowest_data = (uintptr_t)&__global_base;
    uintptr_t stack = (uintptr_t)&local;
    if (lowest_data < SWR_DATA_HI || (uintptr_t)heap < SWR_DATA_HI || stack < SWR_DATA_HI) {
        fprintf(stderr, "[port] wasm32 layout: data %#lx heap %#lx stack %#lx overlap retail [%#x, %#x)\n",
                (unsigned long)lowest_data, (unsigned long)(uintptr_t)heap, (unsigned long)stack,
                SWR_DATA_LO, SWR_DATA_HI);
        abort();
    }
    free(heap);
}
