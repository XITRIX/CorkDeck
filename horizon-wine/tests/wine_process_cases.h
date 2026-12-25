/* A native child in a separate address space speaks Wine's request and
 * reply layouts to the same dispatcher the Switch uses for direct waits.
 * Only the test harness needs POSIX process creation and a socket pair. */
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
extern char **environ;

union process_frame {
    uint64_t align;
    unsigned char bytes[HORIZON_SERVER_FIXED_MESSAGE_SIZE];
    struct request_header header;
    struct event_op_request event;
    struct select_request select;
    struct reply_header reply;
};
struct process_job { unsigned incoming, outgoing, private_handle; };

static void process_io(int fd, void *data, size_t length, int sending)
{
    char *bytes=data;
    while (length) {
        ssize_t n=sending ? write(fd,bytes,length) : read(fd,bytes,length);
        if (n<0 && errno==EINTR) continue;
        assert(n>0);
        length-=n;
        bytes+=n;
    }
}

static unsigned child_request(union process_frame *request, void *data)
{
    union process_frame result;
    process_io(STDIN_FILENO,request,sizeof(*request),1);
    process_io(STDIN_FILENO,data,request->header.request_size,1);
    process_io(STDIN_FILENO,&result,sizeof(result),0);
    assert(!result.reply.reply_size);
    return result.reply.error;
}

static int process_client(void)
{
    struct process_job job;
    process_io(STDIN_FILENO,&job,sizeof(job),0);
    union process_frame signal={.event={.__header.req=REQ_event_op,.handle=job.private_handle,.op=SET_EVENT}};
    assert(child_request(&signal,NULL)==HORIZON_STATUS_INVALID_HANDLE);
    signal.event.handle=job.outgoing;
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; horizon_select_wait_op op; } data={0};
    data.op.op=HORIZON_SELECT_WAIT;
    data.op.handles[0]=job.incoming;
    union process_frame wait={.select={.__header={.req=REQ_select,.request_size=HORIZON_APC_RESULT_SIZE+8},
                                      .size=8}};
    for (unsigned i=0; i<128; ++i) {
        wait.select.timeout=-(clock_ticks()+10000000);
        assert(!child_request(&wait,&data));
        assert(!child_request(&signal,NULL));
    }
    return 0;
}

static void *process_dispatch(void *arg)
{
    int fd=*(int *)arg;
    for (unsigned i=0; i<257; ++i) {
        union process_frame request,reply;
        uint64_t data[8]={0};
        process_io(fd,&request,sizeof(request),0);
        assert(request.header.request_size<=sizeof(data) && !request.header.reply_size);
        process_io(fd,data,request.header.request_size,0);
        /* The endpoint binds the thread identity. The peer sends no pid,
         * pointer, or server object address. */
        assert(horizon_server_sync_call(8,&request,data,request.header.request_size,&reply,NULL,NULL));
        process_io(fd,&reply,sizeof(reply),1);
    }
    return NULL;
}

static void process_table_cases(char *exe)
{
    pthread_t client;
    assert(horizon_process_table_probe());
    assert(!horizon_server_handles && !horizon_root_process.next && !horizon_table_type.obj_count);
    horizon_root_process.id=threads[0].thread.pid=76;
    struct horizon_server_handle_entry *in=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    struct horizon_server_handle_entry *out=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    struct horizon_server_handle_entry *private=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    struct horizon_server_handle_entry *omitted=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    in->access=0x100002;
    horizon_inherit_handle_locked(in->handle,OBJ_INHERIT);
    horizon_inherit_handle_locked(out->handle,OBJ_INHERIT);
    horizon_inherit_handle_locked(omitted->handle,OBJ_INHERIT);
    unsigned list[]={in->handle|1,in->handle,private->handle,0,0xffffffff,0x100};
    unsigned stdio[]={out->handle,0,0};
    struct process *child=horizon_child_table_locked(&horizon_root_process,80,list,6,stdio);
    assert(child && child->id==80 && child->parent_id==76 && child->handles->process==child);
    assert(!horizon_child_table_locked(&horizon_root_process,80,NULL,0,NULL));
    assert(!horizon_child_table_locked(&horizon_root_process,84,NULL,1,NULL));
    assert(!horizon_child_table_locked(&horizon_root_process,0,NULL,0,NULL));
    assert(horizon_handle_count(in->object)==2 && horizon_handle_count(out->object)==2);
    assert(horizon_handle_count(private->object)==1 && horizon_handle_count(omitted->object)==1);
    threads[1].thread.pid=80;
    struct horizon_server_handle_entry *observer=horizon_open_process_locked(child);
    assert(observer && observer->object->process->exit_code==HORIZON_STATUS_PENDING);
    assert(wait_for(4,observer->handle,0,0)==HORIZON_STATUS_TIMEOUT);
    struct process_job job={in->handle,out->handle,private->handle};
    int sockets[2],status;
    pid_t pid;
    char *args[]={exe,"--child",NULL};
    posix_spawn_file_actions_t actions;
    assert(!socketpair(AF_UNIX,SOCK_STREAM,0,sockets));
    assert(!posix_spawn_file_actions_init(&actions));
    assert(!posix_spawn_file_actions_addclose(&actions,sockets[0]));
    assert(!posix_spawn_file_actions_adddup2(&actions,sockets[1],STDIN_FILENO));
    assert(!posix_spawn_file_actions_addclose(&actions,sockets[1]));
    assert(!posix_spawn(&pid,exe,&actions,NULL,args,environ));
    assert(pid!=getpid());
    posix_spawn_file_actions_destroy(&actions);
    close(sockets[1]);
    process_io(sockets[0],&job,sizeof(job),1);
    assert(!pthread_create(&client,NULL,process_dispatch,&sockets[0]));
    for (unsigned i=0; i<128; ++i) {
        assert(!event(4,in->handle,SET_EVENT));
        assert(!wait_for(4,out->handle,-(clock_ticks()+10000000),0));
    }
    assert(!pthread_join(client,NULL));
    close(sockets[0]);
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && !WEXITSTATUS(status));
    struct horizon_server_connection connection={.owner=child};
    horizon_server_current=&connection;
    assert(!horizon_server_find_handle_locked(omitted->handle));
    struct horizon_server_handle_entry *copy=horizon_server_find_handle_locked(in->handle);
    assert(copy!=in && copy->access==in->access && copy->object==in->object);
    assert(horizon_handle_flags_locked(copy->handle,~0u,HANDLE_FLAG_PROTECT_FROM_CLOSE)==HANDLE_FLAG_INHERIT);
    struct horizon_server_handle_entry *other=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    assert(other->handle==private->handle && other->object!=private->object);
    horizon_server_current=NULL;
    assert(horizon_handle_flags_locked(in->handle,0,0)==HANDLE_FLAG_INHERIT);
    assert(horizon_server_find_handle_locked(private->handle)==private);
    assert(!horizon_server_close_object_handle_locked(out->handle));
    assert(horizon_handle_count(horizon_server_find_handle_locked(in->handle)->object)==2);
    struct wait_job job_exit={.handle=observer->handle,.tid=12,.timeout=-(clock_ticks()+10000000)};
    threads[2].thread.pid=76;
    assert(!pthread_create(&client,NULL,queued_wait,&job_exit));
    await_queue(1);
    horizon_drop_child_locked(child,WEXITSTATUS(status));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(client,NULL) && !job_exit.status);
    threads[2].thread.pid=0;
    assert(!wait_for(4,observer->handle,0,0));
    assert(!wait_for(4,observer->handle,0,0));
    assert(child->exiting && child->exit_code==0 && child->end_time>=child->start_time);
    assert(!child->handles && child->parent_id==76 && child->id==80);
    assert(!horizon_server_close_object_handle_locked(observer->handle));
    assert(!horizon_find_process_locked(80) && !horizon_table_type.obj_count);
    assert(horizon_handle_count(in->object)==1);
    while (horizon_server_handles) assert(!horizon_server_close_object_handle_locked(horizon_server_handles->handle));
    threads[1].thread.pid=threads[0].thread.pid=horizon_root_process.id=0;
    puts("Wine process tables: isolation, inheritance, 128 cross-process event round trips and teardown passed");
}
