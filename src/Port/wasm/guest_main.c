/* Start-up of the wasm32 game. The native side passes its working directory (the game
 * directory) as SWR_HOST_CWD; wasi-libc starts in "/", so move there before main. */
#include <stdlib.h>
#include <unistd.h>

__attribute__((constructor)) static void guest_enter_host_cwd(void)
{
    const char* cwd = getenv("SWR_HOST_CWD");
    if (cwd && *cwd) chdir(cwd);
}
