"""Small projection of Wine's generated declarations for compile-only fixtures.

The runtime always includes wine/server_protocol.h.
These tests cannot include Windows headers alongside their fixture types.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]


def wire_struct(name, root=ROOT):
    header = (root / "include/wine/server_protocol.h").read_text()
    return re.search(r"^struct " + name + r"\s*\{.*?^\};", header, re.M | re.S)[0]


def declarations(root=ROOT):
    header = (root / "include/wine/server_protocol.h").read_text()
    pieces = ["/* Generated from wine/server_protocol.h. Do not edit. */"]
    for name in ("data_size_t", "obj_handle_t", "user_handle_t", "thread_id_t"):
        pieces.append(re.search(r"^typedef unsigned int " + name + ";", header, re.M)[0])
    for name in ("object_id_t", "mem_size_t", "client_ptr_t", "abstime_t", "apc_param_t"):
        decl = re.search(r"^typedef [^;\n]+ " + name + ";", header, re.M)[0]
        pieces.append(decl.replace("__int64", "long long"))
    for name in ("enum request", "enum event_op", "enum select_opcode",
                 "struct request_header", "struct reply_header", "struct request_max_size",
                 "struct create_event_request", "struct create_event_reply",
                 "struct event_op_request", "struct event_op_reply",
                 "struct query_event_request", "struct query_event_reply",
                 "struct directory_file_entry", "struct query_directory_file_request",
                 "struct query_directory_file_reply"):
        pieces.append(re.search(r"^" + name + r"\s*\{[^}]*\};", header, re.M)[0])
    for operation in ("create_mutex", "release_mutex", "query_mutex", "create_semaphore",
                      "release_semaphore", "query_semaphore"):
        for direction in ("request", "reply"):
            name = f"struct {operation}_{direction}"
            pieces.append(re.search(r"^" + name + r"\s*\{[^}]*\};", header, re.M)[0])
    pieces.append(re.search(r"^#define SELECT_ALERTABLE +\d+", header, re.M)[0])
    nt = (root / "include/winnt.h").read_text()
    pieces.append(re.search(r"^#define MAXIMUM_WAIT_OBJECTS +\d+", nt, re.M)[0])
    pieces.append(re.search(r"^union select_op\n\{.*?^\};", header, re.M | re.S)[0])
    server = (root / "dlls/ntdll/unix/horizon.c").read_text()
    pieces.extend(re.findall(r"^typedef .* horizon_select_\w+_op;", server, re.M))
    return "\n".join(pieces) + "\n"
