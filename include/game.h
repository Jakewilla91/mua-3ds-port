#ifndef GAME_H
#define GAME_H

#include <stdbool.h>

/* Entry points for the (to-be-decompiled) game logic. */
bool game_init(void);
void game_update(float dt);   /* simulation step */
void game_render(void);       /* issues platform gfx calls only */
void game_shutdown(void);

/* Number of probe resources (meshes/textures) game_init could not create. The game runs
 * degraded rather than aborting; 0 means everything is up. */
int game_failed_resources(void);

#endif
