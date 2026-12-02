#ifndef PLATFORM_VI_H
#define PLATFORM_VI_H

/* VIWaitForRetrace(): the Wii SDK's "wait for the next video frame" call. The name is kept exactly so decompiled
 * game code that calls it links unchanged.
 *
 * In this port it is the LOCKSTEP BARRIER (net/lockstep.h):
 *   - no lockstep session installed: returns immediately. Frame pacing stays with plat_frame_begin/end.
 *   - session installed: ends the current frame (publishes this machine's pad for frame + 1 + input_delay,
 *     records the game's state hash if the session has a hash hook), then blocks, pumping the network, until
 *     the inputs of every player for the next frame are known. It returns early, never hangs, if the session
 *     fails (peer disconnected, state hashes differ, overflow) or the system asks the program to quit; the
 *     caller must then check lockstep_status() and leave the session.
 * While a session is installed, plat_input_poll_player(n) returns the agreed inputs for ALL players, player 0
 * included (so every machine sees the same delayed input), and the live pad is sampled only here.
 *
 * ASSUMED, NOT YET CHECKED AGAINST THE GAME (needs the decompilation): that the game calls this once per frame,
 * after finishing the frame's update and before reading pads for the next one. If it calls it at another point
 * in the loop the effect is only a different (still consistent) placement of the barrier, but if it calls it
 * more or less than once per frame the frame counter and the barrier will not match. */
void VIWaitForRetrace(void);

#endif
