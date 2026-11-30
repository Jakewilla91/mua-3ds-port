#include <stdio.h>
#include "game.h"
#include "platform/platform.h"

int main(void)
{
    if (!plat_init()) plat_fatal("plat_init failed");
    if (!game_init()) plat_fatal("game_init failed (see log: game_init lines)");
    plat_log("main: entering loop");

    uint64_t last = plat_time_ms();
    while (plat_frame_begin()) {
        uint64_t now = plat_time_ms();
        float dt = (float)(now - last) / 1000.0f;
        last = now;

        game_update(dt);
        game_render();
        plat_audio_update();
        plat_frame_end();
    }

    game_shutdown();
    plat_shutdown();
    return 0;
}
