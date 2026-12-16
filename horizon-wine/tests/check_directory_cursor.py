"""Run the Switch 2 directory request handler against host directories."""
import pathlib
import tempfile
import subprocess

text = (pathlib.Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/horizon.c").read_text()
def extract(start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos)]

fixture = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <fnmatch.h>
#define __SWITCH2__ 1
#define HORIZON_STATUS_INVALID_PARAMETER 1
#define HORIZON_STATUS_NO_MEMORY 2
#define HORIZON_STATUS_INVALID_HANDLE 3
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH 4
#define HORIZON_STATUS_INFO_LENGTH_MISMATCH 5
#define HORIZON_SERVER_OBJECT_FILE 1
struct horizon_server_request_header { unsigned reply_size; };
struct horizon_server_reply_header { unsigned error, reply_size; };
struct horizon_server_object {
    int type, file_is_dir, dir_queried;
    char *file_name, *dir_mask;
    unsigned dir_enum_index;
    DIR *dir_cursor;
};
struct horizon_server_handle_entry {struct horizon_server_object *object;};
struct horizon_server_connection {int reply_fd;};
static pthread_mutex_t horizon_server_objects_mutex=PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry entry0;
#define horizon_server_find_handle_locked(a) (&entry0)
#define horizon_server_dir_mask_from_utf16(data,size) strdup((const char*)data)
#define horizon_server_errno_status(e) 7
#define horizon_dir_scan_end_status(first) ((first)?8:9)
#define horizon_server_wildcard_match(mask,name) (!(mask)||!fnmatch(mask,name,0))
#define horizon_dir_entry_is_resource_fork(dir,name) (!strncmp(name,"._",2))
#define horizon_report_resource_fork(dir,name) ((void)0)
#define horizon_server_utf16_name_len(name) strlen(name)
#define horizon_server_write_utf16_name(p,name) memcpy(p,name,strlen(name))
#define horizon_trace(...) ((void)0)
static char last[256];
static unsigned opens, closes;
static DIR *count_open(const char *p){++opens;return opendir(p);}
static int count_close(DIR *d){++closes;return closedir(d);}
#define opendir count_open
#define closedir count_close
''' + extract('struct horizon_directory_file_entry\n','struct horizon_new_thread_request') + r'''
static int horizon_server_write_reply(int fd,struct horizon_query_directory_file_reply *r,
                                      unsigned size,unsigned char *out,unsigned len){
    if(out){memcpy(last,out+sizeof(struct horizon_directory_file_entry),r->total_len);last[r->total_len]=0;}
    return r->header.error;
}
''' + extract('static unsigned horizon_open_cursors;', '#endif') + extract(
    'static int horizon_server_handle_query_directory_file(', '\n/******') + r'''
static int query(struct horizon_server_object *o,int restart,unsigned limit){
    struct horizon_query_directory_file_request req={{limit},1,restart};
    struct horizon_server_connection c={0};
    entry0.object=o;
    return horizon_server_handle_query_directory_file(&c,(void*)&req,(void*)"*.dat",restart?6:0);
}
int main(int argc,char **argv){
    struct horizon_server_object o={1,1,0,argv[1]}, others[13]={0};
    char first[256]; int seen[512]={0};
    assert(!query(&o,1,512)); strcpy(first,last);
    assert(query(&o,0,1)==5 && !o.dir_cursor);
    seen[atoi(last)]=1;
    for(int i=1;i<512;i++){
        assert(!query(&o,0,512));
        int index=atoi(last);assert(index>=0 && index<512 && !seen[index]++);
    }
    assert(query(&o,0,512)==9 && opens==2 && closes==2);
    assert(!query(&o,1,512) && !strcmp(last,first));
    assert(!query(&o,1,512) && !strcmp(last,first));
    horizon_close_cursor(&o);free(o.dir_mask);
    for(int i=0;i<13;i++){
        others[i]=(struct horizon_server_object){1,1,0,argv[1]};
        assert(!query(&others[i],1,512));
    }
    assert(horizon_open_cursors==12 && !others[12].dir_cursor);
    assert(!query(&others[12],0,512) && strcmp(last,first));
    for(int i=0;i<13;i++){horizon_close_cursor(&others[i]);free(others[i].dir_mask);}
    assert(!horizon_open_cursors && opens==closes);
}
'''
with tempfile.TemporaryDirectory() as work:
    root = pathlib.Path(work)
    for n in range(512):
        (root / f"{n}.dat").touch()
    (root / "._123.dat").touch()
    exe = root / "test"
    subprocess.run(["cc", "-x", "c", "-", "-pthread", "-fsanitize=address,undefined",
                    "-o", exe], input=fixture, text=True, check=True)
    subprocess.run([exe, root], check=True)
print("512 files, two opens including retry, restart, filtering, cursor limits and close passed")
