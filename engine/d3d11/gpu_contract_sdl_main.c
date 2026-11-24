/* HOST GPU harness owns SDL video/Vulkan-loader setup. The donor SDL WSI
 * extension provider calls SDL_Vulkan_GetInstanceExtensions before any test
 * creates a window; SDL requires this setup even for device-only contracts. */
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <stdio.h>
int se64_contract_main(void);
int main(void) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "GPU harness SDL_Init: %s\n", SDL_GetError());
        return 90;
    }
    if (SDL_Vulkan_LoadLibrary(NULL) != 0) {
        fprintf(stderr, "GPU harness SDL_Vulkan_LoadLibrary: %s\n", SDL_GetError());
        SDL_Quit();
        return 91;
    }
    int rc = se64_contract_main();
    SDL_Vulkan_UnloadLibrary();
    SDL_Quit();
    return rc;
}
