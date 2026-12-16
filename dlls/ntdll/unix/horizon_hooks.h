/* Host for server/hook.c. All calls under horizon_server_objects_mutex.
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef HORIZON_HOOKS_H
#define HORIZON_HOOKS_H
struct horizon_hooks;
unsigned int horizon_hook_alloc( user_handle_t *handle );
void horizon_hook_free( user_handle_t handle );
void horizon_hook_destroy( struct horizon_hooks *hooks );
void horizon_hook_request( struct horizon_hooks **hooks, unsigned int tid, queue_shm_t *shm,
                           const union generic_request *request, const void *data, data_size_t len,
                           union generic_reply *reply, WCHAR *module );
#endif
