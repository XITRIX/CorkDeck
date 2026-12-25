"""Run the Horizon pipe implementation with mock newlib descriptors."""
from pathlib import Path
from wine_protocol import declarations, wire_struct
import tempfile, subprocess, sys, re
root=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/'horizon-wine/tools'))
from wine_server_core import generate
source=(Path(__file__).resolve().parents[2]/'dlls/ntdll/unix/horizon.c').read_text()
def section(start,end):
    i=source.index(start)
    return source[i:source.index(end,i)]
fixture=r'''
#include <stdlib.h>
#include <stdint.h>
typedef int64_t timeout_t;
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <pthread.h>
#include <sys/types.h>
#define min(a,b) ((a)<(b)?(a):(b))
#define horizon_cond_wait_quit pthread_cond_wait
struct _reent {int err;};
static void horizon_set_reent_errno(struct _reent *r,int e){r->err=e;}
static struct {unsigned pipes;} horizon_lifecycle;
struct horizon_server_connection;
static void horizon_server_resume(struct horizon_server_connection *c);
''' + section('#define HORIZON_PIPE_BUFFER_SIZE','struct horizon_fd_message') + section('static void horizon_pipe_destroy(', 'static void horizon_cond_wait_quit(') + section('static ssize_t horizon_pipe_message_write(','static int horizon_pipe_fstat_r(') + r'''
void wine_nx_wait_begin(const void *p,int a,int b){}
void wine_nx_wait_end(void){}
static struct horizon_pipe_file *ends[2];
static struct {void *fileStruct;} handles[2]={{ends},{ends+1}};
static int next,fail;
static int horizon_pipe_install_device(void){return 1;}
static int __alloc_handle(int dev){return next==fail?-1:next++;}
#define __get_handle(i) (&handles[i])
static int mock_close(int fd){assert(fd>=0 && fd<2 && ends[fd]);return horizon_pipe_close_r(NULL,ends+fd);}
#define close mock_close
''' + section('static void horizon_pipe_init_channel(','static int horizon_fd_queue_push') + r'''
#define HORIZON_SERVER_OBJECT_NAMED_PIPE 1
#define HORIZON_NAMED_PIPE_SERVER_END 0x8000
struct horizon_server_object {
    int type,pipe_flags;
    unsigned pipe_client_pid,pipe_server_pid,pipe_maxinstances,name,file_access,file_options,file_sharing;
    int file_fd,file_peer_fd;
};
struct horizon_server_handle_entry {
    struct horizon_server_object *object;
    struct horizon_server_handle_entry *next;
    unsigned handle,access;
};
static struct horizon_server_handle_entry *horizon_server_handles;
static int horizon_named_pipe_name_equal(struct horizon_server_object *o,const unsigned char *n,unsigned size){
    return size==1 && o->name==*n;
}
''' + section('static int horizon_pipe_instance_available(', 'static int horizon_server_handle_create_named_pipe(') + declarations() + wire_struct('create_named_pipe_request') + wire_struct('create_named_pipe_reply') + r'''
#define FILE_READ_DATA 1
#define FILE_WRITE_DATA 2
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_OPEN 1
#define FILE_CREATE 2
#define FILE_OPEN_IF 3
#define HORIZON_NAMED_PIPE_MESSAGE_STREAM_WRITE 1
#define HORIZON_NAMED_PIPE_MESSAGE_STREAM_READ 2
struct horizon_server_connection { int reply_fd; unsigned pid; };
static struct horizon_server_connection creator={.pid=76};
struct horizon_object_name { const unsigned char *name; unsigned name_len; };
static struct create_named_pipe_reply result;
static pthread_mutex_t horizon_server_objects_mutex=PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_object endpoint={.type=HORIZON_SERVER_OBJECT_NAMED_PIPE};
static struct horizon_server_handle_entry endpoint_entry={&endpoint,NULL,42};
static int horizon_server_parse_object_attributes(const unsigned char *data,unsigned len,struct horizon_object_name *n){
    n->name=data; n->name_len=len; return 0;
}
#define horizon_file_map_access(x) (x)
#define horizon_server_errno_status(e) (e)
#define horizon_server_find_named_pipe_locked(n,len) NULL
#define horizon_server_create_handle_locked(t) (&endpoint_entry)
#define horizon_server_set_object_name(o,n) 0
#define horizon_server_unlink_handle_locked(e) abort()
#define horizon_server_write_reply(fd,r,n,p,l) (result=*(r),0)
''' + '\n'.join(line for line in source.splitlines() if line.startswith(('#define HORIZON_STATUS_','#define HORIZON_FSCTL_PIPE_'))) + '\n' + section('static int horizon_server_handle_create_named_pipe(', 'static int horizon_server_handle_set_named_pipe_info(') + r'''
static struct horizon_pipe *horizon_pipe_from_fd(int fd){return ends[fd]->pipe;}
#define STATUS_ILLEGAL_FUNCTION 0xc00000afu
#define STATUS_INFO_LENGTH_MISMATCH HORIZON_STATUS_INFO_LENGTH_MISMATCH
#include "horizon_pipe_query.h"
#include "wine_scm_pipe_cases.h"
static void check_rpc_endpoint(void){
    struct create_named_pipe_request req={.access=3,.options=0,.sharing=3,.flags=3,
        .maxinstances=0xffffffffu,.insize=5840,.outsize=5840,.disposition=FILE_OPEN_IF};
    next=0; fail=-1;
    horizon_server_handle_create_named_pipe(&creator,(const void*)&req,(const unsigned char*)"X\0",2);
    assert(!result.__header.error && result.created && result.handle==42);
    assert(endpoint.file_fd==1 && endpoint.file_peer_fd==0 && endpoint.pipe_flags==0x8003);
    assert(endpoint.pipe_maxinstances==0xffffffffu && ends[0]->pipe->messages);
    assert(endpoint.pipe_server_pid==76 && endpoint_entry.access==3);
    unsigned out[32],written;
    struct _reent r={0};
    char buf[16];
    #define attr(name,n) horizon_pipe_query_locked(&endpoint,HORIZON_FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE,name,sizeof(name),(void*)out,n,&written)
    #define peek(n) horizon_pipe_query_locked(&endpoint,HORIZON_FSCTL_PIPE_PEEK,NULL,0,(void*)out,n,&written)
    assert(peek(16)==0xc00000ad && !written);
    endpoint.pipe_client_pid=80;
    endpoint.file_peer_fd=-1;
    assert(!attr("ServerProcessId",4) && written==4 && out[0]==76);
    assert(!attr("ClientProcessId",4) && written==4 && out[0]==80);
    assert(attr("ClientProcessId",3)==HORIZON_STATUS_INFO_LENGTH_MISMATCH && !written);
    assert(attr("ClientProcess",4)==0xc00000af && !written);
    assert(peek(15)==HORIZON_STATUS_INFO_LENGTH_MISMATCH && !written);
    assert(!peek(16) && written==16 && out[0]==3 && !out[1] && !out[3]);
    struct horizon_pipe *p=ends[1]->pipe;
    for(int k=1;k<=8;k++){
        p->head=p->tail=HORIZON_PIPE_BUFFER_SIZE-k;
        assert(horizon_pipe_write_r(&r,ends,"hello",5)==5);
        assert(horizon_pipe_write_r(&r,ends,"world!",6)==6);
        assert(peek(19)==HORIZON_STATUS_BUFFER_OVERFLOW && written==19);
        assert(out[1]==11 && !out[2] && out[3]==5 && !memcmp(out+4,"hel",3));
        assert(!peek(64) && written==21 && !memcmp(out+4,"hello",5));
        assert(horizon_pipe_read_r(&r,ends+1,buf,2)==2 && !memcmp(buf,"he",2));
        assert(!peek(64) && written==19 && out[1]==9 && out[3]==3 && !memcmp(out+4,"llo",3));
        assert(horizon_pipe_read_r(&r,ends+1,buf,8)==3);
        assert(horizon_pipe_read_r(&r,ends+1,buf,8)==6 && !memcmp(buf,"world!",6));
    }
    p->messages=0;
    assert(horizon_pipe_write_r(&r,ends,"data",4)==4);
    close(0);
    assert(!peek(18) && written==18 && out[0]==4 && out[1]==4 && !out[3] && !memcmp(out+4,"da",2));
    assert(horizon_pipe_read_r(&r,ends+1,buf,4)==4 && !memcmp(buf,"data",4));
    assert(peek(16)==HORIZON_STATUS_PIPE_BROKEN && !written);
    close(1);
    next=0;
    req.flags=0; req.maxinstances=1; req.insize=req.outsize=256;
    horizon_server_handle_create_named_pipe(&creator,(const void*)&req,(const unsigned char*)"S\0",2);
    assert(!result.__header.error && result.created && result.handle==42);
    assert(ends[1]->pipe->duplex && !ends[1]->pipe->messages && !endpoint.file_options);
    check_scm_protocol();
    assert(horizon_pipe_write_r(&r,ends+1,"cmd",3)==3);
    assert(horizon_pipe_read_r(&r,ends,buf,sizeof(buf))==3 && !memcmp(buf,"cmd",3));
    close(0);close(1);
    req.maxinstances=0;
    horizon_server_handle_create_named_pipe(&creator,(const void*)&req,(const unsigned char*)"X\0",2);
    assert(result.__header.error==HORIZON_STATUS_INVALID_PARAMETER && !result.handle);
}
static void *send_bytes(void *arg){
    static char buf[200000];
    assert(horizon_pipe_write_r(NULL,arg,buf,sizeof buf)==sizeof buf);
    return NULL;
}
static void *receive_bytes(void *arg){
    char buf[8000];
    int total=0;
    while(total<200000){
        int n=horizon_pipe_read_r(NULL,arg,buf,sizeof buf);
        assert(n>0);
        total+=n;
    }
    assert(total==200000);
    return NULL;
}
static pthread_t parked_reader;
static int resumes;
static void horizon_server_resume(struct horizon_server_connection *c){
    assert((void*)c==(void*)ends && ++resumes==1);
    assert(!pthread_mutex_trylock(&ends[0]->pipe->mutex));
    assert(!ends[0]->pipe->parked);
    pthread_mutex_unlock(&ends[0]->pipe->mutex);
    assert(!pthread_create(&parked_reader,NULL,receive_bytes,ends));
}
int main(void){
    check_rpc_endpoint();
    struct horizon_server_object server={.type=1,.pipe_flags=0x8003,.pipe_maxinstances=2,.name=1},second=server;
    struct horizon_server_handle_entry alias={&server,NULL},h={&server,&alias};
    horizon_server_handles=&h;
    unsigned char name=1;
    assert(horizon_pipe_instance_available(&server,&name,1));
    alias.object=&second;
    assert(!horizon_pipe_instance_available(&server,&name,1));
    struct horizon_server_object third=server;
    struct horizon_server_handle_entry spare={&second,NULL};
    alias.next=&spare;
    server.pipe_maxinstances=3;
    assert(horizon_pipe_instance_available(&server,&name,1));
    spare.object=&third;
    assert(!horizon_pipe_instance_available(&server,&name,1));
    server.pipe_maxinstances=0xffffffffu;
    assert(horizon_pipe_instance_available(&server,&name,1));
    alias.next=NULL;
    server.pipe_maxinstances=2;
    second.name=2;
    assert(horizon_pipe_instance_available(&server,&name,1));
    server.pipe_maxinstances=1;
    assert(!horizon_pipe_instance_available(&server,&name,1));
    int fd[2]; char buf[12]; struct _reent r;
    for(int duplex=0;duplex<=1;duplex++){
        for(fail=0;fail<2;fail++){
            next=0;
            assert(horizon_pipe_pair(fd,duplex,duplex)==-1 && fd[0]==-1 && fd[1]==-1);
            assert(!ends[0] && !ends[1] && !horizon_lifecycle.pipes);
        }
    }
    next=0; fail=-1;
    assert(!horizon_pipe(fd));
    ends[0]->pipe->parked=(struct horizon_server_connection *)ends;
    send_bytes(ends+1);
    assert(resumes==1 && !pthread_join(parked_reader,NULL));
    assert(horizon_pipe_write_r(&r,ends,"x",1)==-1 && r.err==EBADF);
    assert(horizon_pipe_read_r(&r,ends+1,buf,1)==-1 && r.err==EBADF);
    assert(horizon_pipe_write_r(&r,ends+1,"a",1)==1 && horizon_pipe_read_r(&r,ends,buf,1)==1);
    close(0);close(1);
    next=0;
    assert(!horizon_pipe_pair(fd,1,1));
    static char large[65536];
    assert(horizon_pipe_write_r(&r,ends,large,65536)==-1 && r.err==EMSGSIZE);
    assert(horizon_pipe_write_r(&r,ends,large,65531)==65531);
    assert(horizon_pipe_read_r(&r,ends+1,large,65536)==65531);
    for(int n=0;n<20000;n++){
        assert(horizon_pipe_write_r(&r,ends,"hello",5)==5);
        assert(horizon_pipe_write_r(&r,ends,"bye",3)==3);
        assert(horizon_pipe_read_r(&r,ends+1,buf,2)==2 && !memcmp(buf,"he",2));
        assert(horizon_pipe_read_r(&r,ends+1,buf,12)==3 && !memcmp(buf,"llo",3));
        assert(horizon_pipe_read_r(&r,ends+1,buf,12)==3 && !memcmp(buf,"bye",3));
    }
    assert(horizon_pipe_write_r(&r,ends+1,"back",4)==4);
    close(1);
    assert(horizon_pipe_read_r(&r,ends,buf,12)==4 && !memcmp(buf,"back",4));
    assert(!horizon_pipe_read_r(&r,ends,buf,12));
    close(0);
    assert(!horizon_lifecycle.pipes);
    for(int k=0;k<2;k++){
        next=0;
        assert(!horizon_pipe_pair(fd,1,0));
        assert(horizon_pipe_write_r(&r,ends,"ab",2)==2);
        assert(horizon_pipe_write_r(&r,ends+1,"c",1)==1);
        assert(horizon_pipe_read_r(&r,ends,buf,12)==1 && buf[0]=='c');
        assert(horizon_pipe_read_r(&r,ends+1,buf,12)==2 && !memcmp(buf,"ab",2));
        pthread_t threads[4];
        for(int i=0;i<4;i++)assert(!pthread_create(&threads[i],NULL,i<2?send_bytes:receive_bytes,ends+(i&1)));
        for(int i=0;i<4;i++)pthread_join(threads[i],NULL);
        close(k);
        assert(!horizon_pipe_read_r(&r,ends+1-k,buf,1));
        assert(horizon_pipe_write_r(&r,ends+1-k,"d",1)==-1 && r.err==EPIPE);
        close(1-k);
        assert(!horizon_lifecycle.pipes);
    }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    (Path(tmp)/'wine_server_pipe.inc').write_text(generate(pipe=True))
    rpc=(root/'programs/services/rpc.c').read_text()
    idl=(root/'include/wine/svcctl.idl').read_text()
    defines=re.findall(r'cpp_quote\("(#define SERVICE_(?:PROTOCOL_MAGIC|CONTROL_START|CONTROL_FORWARD_FLAG) .+?)"\)',idl)
    assert len(defines)==3
    wire=idl[idl.index('typedef struct service_start_info_t'):idl.index('} service_start_info;')+len('} service_start_info;')]
    sender=rpc[rpc.index('static BOOL process_send_command('):rpc.index('DWORD __cdecl svcctl_StartServiceW(')]
    (Path(tmp)/'wine_scm_send.inc').write_text('\n'.join(defines+[wire,sender]))
    exe=Path(tmp)/'pipe'
    subprocess.run(['cc','-fshort-wchar','-I',Path(__file__).parent,'-I',tmp,'-I',root/'dlls/ntdll/unix','-pthread','-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True,timeout=10)
print('128 upstream Wine service control round trips, overlapped RPC endpoint, instance limits, duplicate handles, framed messages, short reads, wraparound, peer close and descriptor failures passed')
