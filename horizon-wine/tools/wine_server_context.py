#!/usr/bin/env python3
"""Build the register transfer part of Wine's thread context server.

Horizon owns thread lookup and cooperative suspension. Once the target is
parked, Wine's get/set algorithms can operate on its two live select records.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]


def generate(root=ROOT):
    source = (root / "server/thread.c").read_text()
    out = [source.split("*/", 1)[0] + "*/\n",
           "/* Generated from server/thread.c by wine_server_context.py. */\n",
           "#include <assert.h>\n"]
    for name in ("CTX_NATIVE", "CTX_WOW"):
        definition, = re.findall("^#define " + name + " .*", source, re.M)
        out.append(definition + "\n")

    def take(section, begin, end):
        start = source.index(section)
        stop = source.index("\n}", start) + 2
        part = source[start:stop]
        if part.count(begin) != 1 or (end and part.count(end) != 1):
            raise ValueError(f"review server/thread.c {section}")
        first = start + part.index(begin)
        last = start + part.index(end) if end else stop
        if last <= first:
            raise ValueError(f"invalid block in {section}")
        out.append(f'#line {source.count(chr(10), 0, first)+1} "server/thread.c"\n')
        out.append(source[first:last] + "\n")

    take("static void copy_context(", "static void copy_context(", None)
    out.append(r"""
/* The ARM64 Wine wire layout stores FP and LR in the integer array,
 * but the Unix converter treats them as CONTROL. Preserve that split
 * for both reads and writes, including integer-only updates. */
static void horizon_copy_context( struct context_data *to, const struct context_data *from, unsigned int flags )
{
    if (from->machine == HORIZON_IMAGE_FILE_MACHINE_ARM64 &&
        (flags & (SERVER_CTX_CONTROL | SERVER_CTX_INTEGER)))
    {
        const struct context_data *control = (flags & SERVER_CTX_CONTROL) ? from : to;
        uint64_t fp = control->integer.arm64_regs.x19[10], lr = control->integer.arm64_regs.x19[11];
        copy_context( to, from, flags );
        to->integer.arm64_regs.x19[10] = fp;
        to->integer.arm64_regs.x19[11] = lr;
    }
    else copy_context( to, from, flags );
}

struct horizon_context_view { struct context_data *regs; unsigned int status; };
#define copy_context horizon_copy_context
#define set_reply_data_size(bytes) ((size = (bytes)) ? result : NULL)
static unsigned int horizon_read_context( const struct get_thread_context_request *req,
                                          struct context_data *regs, struct context_data result[2] )
{
    struct horizon_context_view snapshot = { regs, 0 }, *thread_context = &snapshot;
    struct context_data *context;
    unsigned int size = 0;
""")
    take("DECL_HANDLER(get_thread_context)", "        unsigned int native_flags = req->flags", "\n    }\n    else\n    {\n        set_error( thread_context->status );")
    out.append(r"""
    return size;
}
#undef set_reply_data_size

static void horizon_write_context( const struct set_thread_context_request *req, struct context_data *regs,
                                   const struct context_data *contexts, unsigned int ctx_count )
{
    struct horizon_context_view snapshot = { regs, 0 };
    struct { struct horizon_context_view *context; } target = { &snapshot }, *thread = &target;
    unsigned int flags;
""")
    take("DECL_HANDLER(set_thread_context)", "            const int is_pending", "\n        }\n    }\n\n    release_object( thread );")
    out.append(r"""
}
#undef copy_context
#undef CTX_WOW
#undef CTX_NATIVE
""")
    return "".join(out)


if __name__ == "__main__":
    Path(sys.argv[1]).write_text(generate())
