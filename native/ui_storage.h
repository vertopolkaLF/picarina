#pragma once

// Windows x64 reserves regions on 64 KiB boundaries, but commits them a
// page at a time. A small panel rarely fills a page of each instance type.
enum { PP_UI_BLOCK = 4096 };

static inline bool pp_commit_pages(void *base, size_t *committed, size_t bytes, size_t limit) {
    if (bytes > limit) return false;
    if (bytes <= *committed) return true;
    size_t next = (bytes + PP_UI_BLOCK - 1) / PP_UI_BLOCK * PP_UI_BLOCK;
    if (next > limit) next = limit;
    if (!VirtualAlloc((uint8_t *)base + *committed, next - *committed,
                      MEM_COMMIT, PAGE_READWRITE)) return false;
    *committed = next;
    return true;
}
