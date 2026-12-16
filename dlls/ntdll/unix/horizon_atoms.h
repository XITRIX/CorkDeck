/* In-process bindings for server/atom.c. LGPL-2.1-or-later.
 * All entry points run under horizon_server_objects_mutex. */
#ifndef HORIZON_ATOMS_H
#define HORIZON_ATOMS_H

WCHAR horizon_atom_lower( WCHAR ch );
unsigned int horizon_user_atom( const void *name, data_size_t len, int add, atom_t *atom );
unsigned int horizon_grab_user_atom( atom_t value, atom_t *atom );
void horizon_release_user_atom( atom_t atom );
void horizon_atom_request( const union generic_request *request, const void *data, data_size_t len,
                           union generic_reply *reply, WCHAR *name );
#endif
