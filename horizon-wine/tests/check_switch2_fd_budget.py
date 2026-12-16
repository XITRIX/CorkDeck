"""Check the real Wine startup pipe and get_handle_fd paths under descriptor pressure."""
from pathlib import Path
import tempfile, subprocess

unix = Path(__file__).resolve().parents[2] / "dlls/ntdll/unix"
def function(file, signature):
    src = (unix/file).read_text()
    i = src.index(signature)
    return src[i:src.index("\n}", i)+2] + "\n"

fixture = r'''
#include <assert.h>
#include <errno.h>
#include <string.h>
#define __SWITCH__ 1
#define __SWITCH2__ 1
struct thread_data {int wait_fd[2],reply_fd;};
static int sent, pipes;
static int server_pipe(int *p) {pipes++;p[0]=10;p[1]=11;return 0;}
static void wine_server_send_fd(int fd) {assert(fd==11);sent++;}
#define server_protocol_perror(x) assert(0)
struct horizon_server_connection {int reply_fd;};
struct get_handle_fd_request {unsigned handle;};
struct get_handle_fd_reply {struct {unsigned error;} __header; int cacheable,type,access,options;};
struct object {int type,file_fd,file_is_dir,file_access,file_options;};
struct horizon_server_handle_entry {struct object *object;};
static struct object obj;
static struct horizon_server_handle_entry mock_entry={&obj};
static struct get_handle_fd_reply result;
enum {HORIZON_SERVER_OBJECT_FILE=1,HORIZON_SERVER_OBJECT_MAPPING,HORIZON_SERVER_OBJECT_SOCK,
      HORIZON_SERVER_OBJECT_NAMED_PIPE,HORIZON_FD_TYPE_SOCKET,HORIZON_FD_TYPE_CHAR,HORIZON_FD_TYPE_FILE,
      HORIZON_STATUS_INVALID_HANDLE,HORIZON_STATUS_BAD_DEVICE_TYPE,HORIZON_STATUS_OBJECT_TYPE_MISMATCH,
      FILE_READ_DATA=1,FILE_WRITE_DATA=2,FILE_APPEND_DATA=4};
static int locked, fail, queued;
#define pthread_mutex_lock(x) assert(!locked++)
#define pthread_mutex_unlock(x) assert(locked--==1)
#define horizon_server_find_handle_locked(h) (&mock_entry)
#define horizon_server_errno_status(e) (e)
#define horizon_trace(...) assert(!locked)
#define horizon_fd_queue_try_dup(q,fd,h,o) (fail ? fail : (++queued,0))
#define horizon_server_write_reply(fd,r,n,p,l) (result=*(r),0)
''' + function("server.c","static int init_thread_pipe( struct thread_data *data )") + function(
    "horizon.c","static int horizon_server_handle_get_handle_fd(") + r'''
int main(void) {
    struct thread_data data={0};
    assert(init_thread_pipe(&data)==11 && data.reply_fd==10 && pipes==1 && sent==1);
    assert(data.wait_fd[0]==-1 && data.wait_fd[1]==-1);
    struct get_handle_fd_request req={42};
    for(int type=1;type<=4;type++){
        obj.type=type;
        queued=0;
        fail=EMFILE;
        horizon_server_handle_get_handle_fd(NULL,(void*)&req);
        assert(!locked && result.__header.error==EMFILE && !result.cacheable && !queued);
        fail=EBADF;
        horizon_server_handle_get_handle_fd(NULL,(void*)&req);
        assert(result.__header.error==HORIZON_STATUS_INVALID_HANDLE && !result.cacheable && !queued);
        fail=0;
        horizon_server_handle_get_handle_fd(NULL,(void*)&req);
        assert(!result.__header.error && queued==1 && result.cacheable==(type>=3));
    }
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc","-fsanitize=address,undefined","-x","c","-","-o","fd-test"],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(["./fd-test"],cwd=work,check=True)
