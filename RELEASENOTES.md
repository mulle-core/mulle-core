## 0.11.0











* ``mulle_set_union`` / ``mulle_set_intersect`` (and the ``mulle__set_*`` forms) now tolerate a `NULL` `a` and/or `b` operand, treating it as the empty set (`dst` must still be non-`NULL`)
* ``mulle_vararg`` integer promotion is narrowed: only types smaller than `int` are widened to an `int`-sized slot, while `int`-sized and larger values keep their own type, size and alignment (keeping writer and reader in agreement)
* `mulle-thread` reference docs reworked: corrected ``MULLE_THREAD_ONCE_INIT`/once-lifecycle` guidance, atomic ordering rules, mutex/cond/TSS semantics, and Windows/TSan notes


* mulle-slab: a new concurrent, lock-free bump allocator usable as a `struct `mulle_allocator`,` with a fixed-capacity mode
* mulle-allocator: non-aborting ``mulle_allocator_try_*`` / ``mulle_try_*`` functions that return `NULL` instead of invoking the `fail` handler
* mulle-arena: fixed-capacity mode `(`mulle_arena_init_fixed`,` ``mulle_arena_try_alloc`,` ``mulle_arena_get_capacity`)`
* **BREAKING** mulle-spawn is now handle-only: ``mulle_spawn_run`` and the captured `output`/`length` in ``mulle_spawn_result`` are gone in favor of ``mulle_spawn_open`/`wait`/`close``
* **BREAKING** ``mulle_concurrent_pointerset`` is insert-only; ``mulle_concurrent_pointerset_remove`` was dropped


feature: add slab allocator, non-aborting allocation and a handle-based spawn API

* new `mulle-slab` library: concurrent, lock-free bump allocator with an atomic fast path, page reuse and a fixed-capacity mode
* new ``try_`` allocation functions `(`mulle_allocator_try_malloc`,` ``mulle_try_calloc`,` ``mulle_try_reallocarray`,` ...) that return `NULL` instead of aborting on allocation failure
* `mulle-storage` arena gains a fixed-capacity (static) mode: ``mulle_arena_init_fixed`,` ``mulle_arena_try_alloc`` and ``mulle_arena_get_capacity``
* **BREAKING** `mulle-spawn` is now handle-only: ``mulle_spawn_run`` and output capture are gone, and ``mulle_spawn_result`` no longer holds `output`/`length`/`allocator`; start children with ``mulle_spawn_open`` and read the returned descriptors yourself
* `mulle-spawn` adds ``new_session`` (POSIX controlling terminal) and `conpty` (Windows pseudoconsole) options, with an enlarged platform state
* set `intersect`/`union` now accept `NULL` or empty operands instead of dereferencing them, and no longer allocate undersized temporary storage
* `mulle-vararg-builder` integer slots now agree with the reader for types larger than `int`, avoiding representation changes on push


### 0.10.2

* fixes and better tests for mulle-concurrent

### 0.10.1








* updated mulle-c11, mulle-concurrent, mulle-dtostr, mulle-container









* sprintf utf8/utf16/utf32 tests now verify format truncation and `*` width/precision agreement internally instead of printing to stdout
* buffer growstress test validates buffer contents and length, reporting failures via stderr and exit status
* removed golden .stdout files now that tests assert their own correctness

## 0.10.0


* mulle-multififo headers now use ``_mulle_multififo_include_h__`` and ``_mulle_multififo_include_private_h__`` guards, avoiding a clash with mulle-fifo
* raise minimum dependency versions: mulle-allocator 9.0.0, mulle-c11 4.9.1, mulle-rbtree 0.2.1, mulle-buffer 5.2.1, mulle-thread 4.11.0, mulle-utf 6.0.1, mulle-vararg 1.2.3



* version checks now accept older mulle-allocator (>= 8.1.0), mulle-c11 (>= 4.9.0), mulle-buffer (>= 5.2.0), mulle-thread (>= 4.10.0), mulle-utf (>= 6.0.0), mulle-vararg (>= 1.2.2) and mulle-rbtree (>= 0.2.0)
* relaxes compile-time version constraints for downstream users



* add a `mulle-socket` section covering the portable TCP client/server API, Unix-domain sockets, the ``mulle_socket_t`` handle, socket options and timeouts, and the ``read`/`write_all`/`shutdown`/`close`` lifecycle
* add a portable TCP echo example and mark `mulle-socket` (self-contained leaf over the OS) in the dependency graph
* refresh constituent version strings (mulle-data, mulle-container-debug, mulle-http, mulle-slug) in the API toc



feature: update amalgamated snapshots to 0.10.0 with new APIs

* add process spawning with ``mulle_spawn_options`` / ``mulle_spawn_open_with_options`,` plus ``mulle_spawn_interrupt/suspend/resume/detach`` and ``MULLE_SPAWN_DESCRIPTOR``
* add ASCII-only unicode predicates `(`mulle_unicode_is_asciidigit/asciiletter/asciispace/asciiidentifierstart/...`)` for deliberately ASCII lexers
* add container mutation pointers `(`*_get_mutation_pointer`)` for `NSFastEnumeration`-style change detection, plus ``mulle_pointerarray_remove_last``
* add C11 ``mulle_c_clz*`` / ``mulle_c_log2_floor`` helpers and ``MULLE_UTF32REGEX_EXTENDED`` character-class escapes and named classes
* concurrent hashtable now rejects out-of-range hashes; new ``mulle_concurrent_hashtable_hash_is_valid`` distinguishes rejection from absence
* add ``mulle_mmap_get_allocation_granularity`` and the ``mulle_allocator_fail_t`` noreturn typedef
* fix ``mulle_utf32_strcspn()`` for single-character search sets




* amalgamate tests into mulle-core so ppl can run ctest standalone


  absolute /opt/fil/bin/filcc path, drop job-level continue-on-error
  VM (vmactions/freebsd-vm); runs once per workflow run









* reorganize mulle-core for improved direct header inclusion with -isystem mulle-core/src


## 0.9.0









feature: migrate amalgamated library to updated mulle-core constituents

* new resizable wait-free ``mulle_concurrent_hashtable`` whose migration state lives in the hash word, so payloads are never destroyed during resize
* new ``mulle_arena`` bump allocator that subclasses ``mulle_allocator`` and can be passed to any allocator-consuming API
* slugify now offers UTF-8-preserving output `(`mulle_utf8_slugify_utf8`),` custom delimiters, and direct-to-buffer variants that keep non-transliterable letters
* new ``mulle_slugify`/`mulle_slugify_with_delimiter`` convenience functions write into a caller-provided buffer without allocation
* mulle-buffer gains flexible/inflexible backing constructors and ``mulle_buffer_do_*`` builder macros, plus a configurable default capacity
* allocators gain `reallocarray` (and strict) variants; string helpers and format strings are now fully `const`-qualified
* expanded C11 and mintomic atomic headers and updated thread portability layer


* new cmake compatible layout for the amalgamation, because why not


### 0.8.1



* **BREAKING** ``mulle_putchar`` signature changed: removed `FILE *fp` parameter, writes to stdout via `putchar()` instead of `fputc(c, fp)`
* -0.0 is no longer normalized to 0.0 in sprintf floating-point conversions; printed per C standard
* mulle-concurrent documentation rewritten with inline C function signatures for API reference












* Initial plan

* Add isolate-msvc-cl-crash.yml workflow for MSVC cl.exe crash isolation
