// The rebuild for mod ExeFS patches the build lacks (rebuild.c).
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void rebuild_init(void);       // after rt_patches_init: starts the rebuild and exits when one is due
// 1 when an enabled mod's patch files wait for a rebuild and a setup left its rebuild command.
int rebuild_pending(void);
// The next start rebuilds again for files whose last rebuild failed or was cancelled (the menu restarts after it).
void rebuild_allow(void);

#ifdef __cplusplus
}
#endif
