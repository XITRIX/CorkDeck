"""Exercise the Switch 2 synchronous Wine HTTP reader with a mock WinINet."""
from pathlib import Path
import tempfile, subprocess

source=(Path(__file__).resolve().parents[2]/'dlls/cryptnet/cryptnet_main.c').read_text()
start=source.index('static BOOL CRYPT_DownloadObject(')
fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t DWORD;
typedef unsigned char BYTE;
typedef int BOOL;
typedef void *HINTERNET, *PCRYPT_RETRIEVE_AUX_INFO;
struct InetContext;
typedef struct { DWORD cbData; BYTE *pbData; } blob;
typedef struct { DWORD cBlob; blob *rgBlob; } array, *PCRYPT_BLOB_ARRAY;
#define MAXDWORD UINT32_MAX
#define TRUE 1
#define FALSE 0
#define ERROR_OUTOFMEMORY 14
#define ERROR_INVALID_DATA 13
static int last_error, fail, calls, remaining, offset, read_error;
#define SetLastError(x) (last_error=(x))
#define GetLastError() last_error
#define CryptMemAlloc(n) (++calls==fail ? NULL : malloc(n))
#define CryptMemRealloc(p,n) (++calls==fail ? NULL : realloc(p,n))
#define CryptMemFree(p) do { free(p); last_error=0; } while(0)
static int InternetReadFile(void *req, BYTE *dst, DWORD size, DWORD *got) {
    if (read_error && offset) { last_error=12002; return 0; }
    *got=remaining>3511 ? 3511 : remaining;
    assert(*got<=size);
    for (unsigned i=0;i<*got;i++) dst[i]=(BYTE)offset++;
    remaining-=*got;
    return 1;
}
''' + source[start:source.index('#else',start)] + r'''
int main(void) {
    for (int i=0;i<=6;i++) {
        array out={0};
        calls=offset=last_error=0; remaining=i==6?0:20000;
        fail=i; read_error=i==5;
        int ok=CRYPT_DownloadObject(0,NULL,NULL,&out,NULL);
        if (i && i<6) {
            assert(!ok && !out.cBlob && !out.rgBlob && last_error==(i==5?12002:14));
        } else {
            assert(ok && out.cBlob==1 && out.rgBlob->cbData==(i==6?0:20000));
            for (unsigned j=0;j<out.rgBlob->cbData;j++) assert(out.rgBlob->pbData[j]==(BYTE)j);
            free(out.rgBlob->pbData); free(out.rgBlob);
        }
    }
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o','test'],cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
print('Short reads, EOF, allocation failures and timeout cleanup passed')
