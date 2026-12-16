"""Run the Horizon pipe implementation with mock newlib descriptors."""
from pathlib import Path
import tempfile, subprocess
source=(Path(__file__).resolve().parents[2]/'dlls/ntdll/unix/horizon.c').read_text()
def section(start,end):
    i=source.index(start)
    return source[i:source.index(end,i)]
fixture=r'''
#include <stdlib.h>
#include <stdint.h>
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
static void horizon_server_resume(struct horizon_server_connection *c){abort();}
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
''' + section('static void horizon_pipe_init_channel(','static void horizon_fd_queue_push') + r'''
#define HORIZON_SERVER_OBJECT_NAMED_PIPE 1
#define HORIZON_NAMED_PIPE_SERVER_END 0x8000
struct horizon_server_object { int type,pipe_flags,pipe_maxinstances,name; };
struct horizon_server_handle_entry {
    struct horizon_server_object *object;
    struct horizon_server_handle_entry *next;
};
static struct horizon_server_handle_entry *horizon_server_handles;
static int horizon_named_pipe_name_equal(struct horizon_server_object *o,const unsigned char *n,unsigned size){
    return size==1 && o->name==*n;
}
''' + section('static int horizon_pipe_second_instance(', 'static int horizon_server_handle_create_named_pipe(') + r'''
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
int main(void){
    struct horizon_server_object server={1,0x8003,2,1},second=server;
    struct horizon_server_handle_entry alias={&server,NULL},h={&server,&alias};
    horizon_server_handles=&h;
    unsigned char name=1;
    assert(horizon_pipe_second_instance(&server,&name,1));
    alias.object=&second;
    assert(!horizon_pipe_second_instance(&server,&name,1));
    second.name=2;
    assert(horizon_pipe_second_instance(&server,&name,1));
    server.pipe_maxinstances=1;
    assert(!horizon_pipe_second_instance(&server,&name,1));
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
    exe=Path(tmp)/'pipe'
    subprocess.run(['cc','-pthread','-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True,timeout=10)
print('Two instances, duplicate handles, framed duplex channels, short reads, wraparound, peer close, simplex and descriptor failures passed')
