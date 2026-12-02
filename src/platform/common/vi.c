#include "platform/vi.h"
#include "platform/platform.h"
#include "net/lockstep.h"

void VIWaitForRetrace(void)
{
    const LsHooks* hooks = NULL;
    Lockstep* ls = lockstep_installed(&hooks);
    if (!ls) return;

    LsInput live;
    bool have_live = false;
    if (hooks->sample) {
        have_live = hooks->sample(hooks->user, &live);
    } else {
        PlatInput pi;
        plat_input_poll(&pi);
        lockstep_input_from_plat(&pi, &live);
        have_live = true;
    }
    if (!have_live) lockstep_input_from_plat(&(PlatInput){ 0 }, &live);

    uint32_t hash = 0;
    bool have_hash = hooks->hash && hooks->hash(hooks->user, &hash);
    lockstep_end_frame(ls, &live, have_hash, hash);

    while (!lockstep_ready(ls)) {
        if (hooks->pump) hooks->pump(hooks->user, plat_time_ms());
        if (lockstep_ready(ls)) break;
        if (plat_quit_requested()) break;
        plat_sleep_ms(1);
    }
}
