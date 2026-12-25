"""Run the launcher's process string packing with Wine's UTF-8 conversion."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
runtime = (root / "horizon-wine/source/runtime.c").read_text()
locale = (root / "dlls/ntdll/locale_private.h").read_text()
env = (root / "dlls/ntdll/unix/env.c").read_text()


def function(source, name):
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2] + "\n"


fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint16_t WCHAR;
typedef unsigned int DWORD, NTSTATUS;
typedef struct { uint16_t Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
#define STATUS_SUCCESS 0
#define STATUS_BUFFER_TOO_SMALL 1
#define STATUS_SOME_NOT_MAPPED 2
#define CP_UTF8 65001
static const struct { unsigned CodePage; } unix_cp = { CP_UTF8 };
#define cp_mbstowcs(...) (assert(0),0)
#undef __APPLE__
"""
fixture += function(locale, "static inline unsigned int decode_utf8_char(")
fixture += function(locale, "static inline NTSTATUS utf8_mbstowcs(")
fixture += function(env, "DWORD ntdll_umbstowcs(")
fixture += function(runtime, "static void put_process_string(")
fixture += r"""
static void check(WCHAR **cursor, const char *input, const WCHAR *expected, size_t bytes)
{
    UNICODE_STRING s;
    WCHAR *start = *cursor;
    put_process_string(cursor, &s, input);
    assert(s.Buffer == start && s.Length + sizeof(WCHAR) == bytes);
    assert(s.MaximumLength == bytes && *cursor == start + bytes / sizeof(WCHAR));
    assert(!memcmp(start, expected, bytes));
}
int main(void)
{
    WCHAR storage[512], *cursor = storage;
    memset(storage, 0xab, sizeof(storage));
#define CHECK(text) check(&cursor, text, u##text, sizeof(u##text))
    CHECK("C:\\Steam\\Game™_ 日本語\\");
    CHECK("C:\\Steam\\Game™_ 日本語;C:\\windows\\system32");
    CHECK("C:\\Steam\\Game™_ 日本語\\Game.exe");
    CHECK("\"C:\\Steam\\Game™_ 日本語\\Game.exe\" --name=🌍");
    CHECK("\\??\\C:\\Steam\\Café\\run.exe");
    CHECK("C:\\Games\\plain.exe");
    CHECK("");
    check(&cursor, NULL, u"", sizeof(u""));
    assert(*cursor == 0xabab);
}
"""
with tempfile.TemporaryDirectory() as temp:
    src = Path(temp) / "test.c"
    src.write_text(fixture)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", str(src), "-o", str(src.with_suffix(""))], check=True)
    subprocess.run([str(src.with_suffix(""))], check=True)
print("Wine process paths, command line, UTF-16 lengths and terminators passed")
