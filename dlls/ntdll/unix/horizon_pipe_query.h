/* Named pipe queries for the in-process Wine server. LGPL-2.1-or-later. */
#ifndef HORIZON_PIPE_QUERY_H
#define HORIZON_PIPE_QUERY_H

/* Adapt the upstream request helpers to one call. The connecting thread
 * may have exited or passed the handle on by the time the query arrives. */
struct pipe_end
{
    unsigned int client_pid, server_pid;
    const void *input;
    void *output;
    unsigned int input_size, capacity, written, status;
};

#define data_size_t unsigned int
#define get_req_data() pipe_end->input
#define get_req_data_size() pipe_end->input_size
#define get_reply_max_size() pipe_end->capacity
#define set_reply_data(p,n) do { memcpy( pipe_end->output, p, n ); pipe_end->written = (n); } while (0)
#define set_error(e) (pipe_end->status = (e))
#include "wine_server_pipe.inc"
#undef set_error
#undef set_reply_data
#undef get_reply_max_size
#undef get_req_data_size
#undef get_req_data
#undef data_size_t

/* Match server/named_pipe.c:pipe_end_peek with Horizon's framed ring in
 * place of Wine's message list. Never consume a length prefix or wake a
 * writer. Both a prefix and the payload may wrap at the end of the ring. */
static unsigned int horizon_pipe_peek( struct horizon_pipe *pipe, unsigned char *output,
                                       unsigned int capacity, unsigned int *written )
{
    unsigned int info[4] = {0}, status = HORIZON_STATUS_SUCCESS;
    size_t pos, bytes, remaining, avail = 0, first = 0, start, count, part;
    if (capacity < sizeof(info)) return HORIZON_STATUS_INFO_LENGTH_MISMATCH;
    if (!pipe) return HORIZON_STATUS_PIPE_DISCONNECTED;
    pthread_mutex_lock( &pipe->mutex );
    if (!pipe->write_open && !pipe->used)
    {
        status = HORIZON_STATUS_PIPE_BROKEN;
        goto done;
    }
    start = pos = pipe->head;
    remaining = pipe->used;
    if (!pipe->messages) avail = remaining;
    else
    {
        bytes = pipe->message_left;
        while (remaining)
        {
            if (!bytes)
            {
                if (remaining < sizeof(uint32_t)) goto malformed;
                for (unsigned int i = 0; i < sizeof(uint32_t); ++i)
                {
                    bytes |= (uint32_t)pipe->buffer[pos] << (8 * i);
                    pos = (pos + 1) % HORIZON_PIPE_BUFFER_SIZE;
                }
                remaining -= sizeof(uint32_t);
            }
            if (bytes > remaining) goto malformed;
            if (!avail) { start = pos; first = bytes; }
            avail += bytes;
            remaining -= bytes;
            pos = (pos + bytes) % HORIZON_PIPE_BUFFER_SIZE;
            bytes = 0;
        }
    }
    info[0] = pipe->write_open ? 3 : 4; /* FILE_PIPE_CONNECTED_STATE or FILE_PIPE_CLOSING_STATE */
    info[1] = avail;
    info[3] = first;
    memcpy( output, info, sizeof(info) );
    count = min( capacity - sizeof(info), pipe->messages ? first : avail );
    part = min( count, HORIZON_PIPE_BUFFER_SIZE - start );
    memcpy( output + sizeof(info), pipe->buffer + start, part );
    memcpy( output + sizeof(info) + part, pipe->buffer, count - part );
    *written = sizeof(info) + count;
    if (count < first) status = HORIZON_STATUS_BUFFER_OVERFLOW;
    goto done;
malformed:
    status = 0xc00000adu; /* STATUS_INVALID_PIPE_STATE */
done:
    pthread_mutex_unlock( &pipe->mutex );
    return status;
}

static unsigned int horizon_pipe_query_locked( struct horizon_server_object *object,
                                               unsigned int code, const void *input, unsigned int size,
                                               unsigned char *out, unsigned int capacity, unsigned int *written )
{
    *written = 0;
    if (object->type != HORIZON_SERVER_OBJECT_NAMED_PIPE) return HORIZON_STATUS_INVALID_DEVICE_REQUEST;
    if (code == HORIZON_FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE)
    {
        struct pipe_end end = { .client_pid = object->pipe_client_pid, .server_pid = object->pipe_server_pid,
            .input = input, .input_size = size, .output = out, .capacity = capacity };
        pipe_end_get_connection_attribute( &end );
        *written = end.written;
        return end.status;
    }
    if (code != HORIZON_FSCTL_PIPE_PEEK) return HORIZON_STATUS_INVALID_DEVICE_REQUEST;
    if (!(object->file_access & FILE_READ_DATA)) return HORIZON_STATUS_ACCESS_DENIED;
    if (object->file_peer_fd != -1) return 0xc00000adu;
    return horizon_pipe_peek( horizon_pipe_from_fd( object->file_fd ), out, capacity, written );
}
#endif
