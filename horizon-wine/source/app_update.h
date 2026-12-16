#pragma once

/* Upstream packages target the original Switch and contain only the NRO
 * and x86 DirectInput. Switch 2 needs its own matched runtime and modules. */
#if defined(__SWITCH__) && !defined(__SWITCH2__)
#define CORKDECK_BUILTIN_UPDATER 1
#endif

int corkdeck_check_update( void *unused );
const char *corkdeck_pending_update(void);
void corkdeck_stop_update(void);
int corkdeck_finish_update( int install );
