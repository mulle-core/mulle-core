# mulle-core

#### 🌋 Amalgamated library of mulle-core + mulle-concurrent + mulle-c

This is an amalgamation of the [mulle-core](//github.com/mulle-core),
[mulle-concurrent](//github.com/mulle-concurrent), and
[mulle-c](//github.com/mulle-c) projects that need not be force-linked. See
the [constituent projects](#Constituents) for documentation, bug reports,
and pull requests.

## Project model

`mulle-core` is a release-time amalgamation, not a second source repository
for all of its constituents. The constituent projects are the canonical source
for the implementations, APIs, behavioral tests, portability tests, and CI.
This repository gathers versioned constituent snapshots into one library and
one envelope header for convenient consumption.

The amalgamated sources are copied from the selected constituent revisions;
they are not independently maintained here. Implementation fixes should be
made in the owning constituent and then brought here by the next
amalgamation. Maintainers may use `mulle-sde` to select dependencies and
regenerate a snapshot, but consumers of a released snapshot do not need
`mulle-sde`.

The amalgamation's own build and release checks focus on the distribution:
compilation, linking, generated manifests, envelope headers, and the supported
Git submodule plus CMake `add_subdirectory` integration. It intentionally does
not duplicate every constituent test suite.

See [the design and project model](dox/DESIGN.md) for the maintainer and
consumer workflow.

mulle-core is tested to build on the following platforms and compiler
matrix:

| OS       | Compiler   | Flags  | Note
|----------|------------|--------|--------------------
| Ubuntu   | GCC        | &nbsp; | 
| Ubuntu   | GCC        | &nbsp; | Out of source build
| Ubuntu   | GCC        | -O3    | 
| Ubuntu   | Clang      | &nbsp; | 
| Ubuntu   | Clang      | Debug  | 
| Ubuntu   | TCC        | &nbsp; | 
| Windows  | MSVC Win32 | &nbsp; |       
| Windows  | MSVC Win64 | &nbsp; |       
| Windows  | GCC        | &nbsp; | 
| macOS    | Clang      | &nbsp; | 
| macOS    | GCC        | &nbsp; | 

The advantages of using **mulle-core** over the individual projects are:

* compiles faster than two dozen individual projects
* you only need to link against one library file
* `#include` statements may remain unchanged or simplify to `#include <mulle-core/mulle-core.h>`

## Tests

The amalgamation vendors the behavioral tests of its constituents under
`test/<constituent>/...` so a plain CMake checkout can exercise the combined
library without `mulle-sde`. Each `*.c` file becomes one CTest test that links
against the amalgamated `mulle-core` target:

``` sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Testing is opt-in (`-DBUILD_TESTING=ON`): building the amalgamation as a
mulle-sde dependency must not build or run the constituent tests. The vendored
tests are snapshots: the canonical source is the owning constituent project, and
the tree is refreshed with `test/amalgamate-tests.sh`. See
[test/README.md](test/README.md) for the file conventions, skip markers and
support files.






## Documentation & Guides

* [API Summary](asset/dox/api/toc)
* [Coder Guide](asset/howto/coder/mulle-core)
* [Debugger Guide](asset/howto/debugger/mulle-core)
* [Verifier Guide](asset/howto/verifier/mulle-core)






## Constituents


| Constituent                                  | Description
|----------------------------------------------|-----------------------
| [mulle-allocator](https://github.com/mulle-c/mulle-allocator) | 🔄 Flexible C memory allocation scheme
| [mulle-buffer](https://github.com/mulle-c/mulle-buffer) | ↗️  A growable C char array and also a stream - on stack and heap
| [mulle-c11](https://github.com/mulle-c/mulle-c11) | 🔀 Cross-platform C compiler glue (and some cpp conveniences)
| [mulle-container](https://github.com/mulle-c/mulle-container) | 🛄 Arrays, hashtables and a queue
| [mulle-data](https://github.com/mulle-c/mulle-data) | #️⃣  A collection of hash functions
| [mulle-http](https://github.com/mulle-c/mulle-http) | 🈚 http URL parser
| [mulle-rbtree](https://github.com/mulle-c/mulle-rbtree) | 🍫 mulle-rbtree organizes data in a red/black tree
| [mulle-regex](https://github.com/mulle-c/mulle-regex) | 📣 Unicode regex library
| [mulle-slug](https://github.com/mulle-c/mulle-slug) | 🐌 Creates URL slugs
| [mulle-unicode](https://github.com/mulle-c/mulle-unicode) | 🈚 Unicode ctype like library
| [mulle-url](https://github.com/mulle-c/mulle-url) | 🈷️ Support for URL parsing
| [mulle-utf](https://github.com/mulle-c/mulle-utf) | 🔤 UTF8-16-32 analysis and manipulation library
| [mulle-vararg](https://github.com/mulle-c/mulle-vararg) | ⏪ Access variable arguments in struct layout fashion in C
| [mintomic](https://github.com/mulle-concurrent/mintomic) | For more information, see [the documentation](http://mintomic.github.io/) or the accompanying blog post, [Introducing Mintomic](http://preshing.com/20130505/introducing-mintomic-a-small-portable-lock-free-api).
| [mulle-aba](https://github.com/mulle-concurrent/mulle-aba) | 🚮 A lock-free, cross-platform solution to the ABA problem
| [mulle-concurrent](https://github.com/mulle-concurrent/mulle-concurrent) | 📶 A lock- and wait-free hashtable, pointer array and pointer set, written in C
| [mulle-fifo](https://github.com/mulle-concurrent/mulle-fifo) | 🐍 mulle-fifo fixed sized producer/consumer FIFOs holding `void *`
| [mulle-linkedlist](https://github.com/mulle-concurrent/mulle-linkedlist) | 🔂 mulle-linkedlist a lock-free intrusive linked list
| [mulle-multififo](https://github.com/mulle-concurrent/mulle-multififo) | 🐛 mulle-multififo multi-producer/multi-consumer FIFO holding `void *`
| [mulle-slab](https://github.com/mulle-concurrent/mulle-slab) | ⚡ Thread-safe bump allocator with atomic fast path
| [mulle-thread](https://github.com/mulle-concurrent/mulle-thread) | 🔠 Cross-platform thread/mutex/tss/atomic operations in C
| [dlfcn-win32](https://github.com/mulle-core/dlfcn-win32) | dlfcn-win32 [![Build status](https://ci.appveyor.com/api/projects/status/celmbkqj0k41fk04/branch/master?svg=true)](https://ci.appveyor.com/project/dlfcn-win32/dlfcn-win32/branch/master)
| [mulle-container-debug](https://github.com/mulle-core/mulle-container-debug) | 🛄 Debugging support for mulle-container
| [mulle-dlfcn](https://github.com/mulle-core/mulle-dlfcn) | ♿️ Shared library helper
| [mulle-dtostr](https://github.com/mulle-core/mulle-dtostr) | 🧶 Double to string conversion
| [mulle-fprintf](https://github.com/mulle-core/mulle-fprintf) | 🔢 mulle-fprintf marries mulle-sprintf to stdio.h
| [mulle-mmap](https://github.com/mulle-core/mulle-mmap) | 🇧🇿 Memory mapped file access
| [mulle-rbtree-debug](https://github.com/mulle-core/mulle-rbtree-debug) | 🍫 mulle-rbtree-debug organizes data in a red/black tree
| [mulle-socket](https://github.com/mulle-core/mulle-socket) | 🧦 TCP that reads the same on both sides of the fence
| [mulle-spawn](https://github.com/mulle-core/mulle-spawn) | 🛸 Run a program, talk to it, outlive it if need be
| [mulle-storage](https://github.com/mulle-core/mulle-sprintf) | 🔢 An extensible sprintf function supporting stdarg and mulle-vararg
| [mulle-sprintf](https://github.com/mulle-core/mulle-sprintf) | 🔢 An extensible sprintf function supporting stdarg and mulle-vararg
| [mulle-time](https://github.com/mulle-core/mulle-time) | 🕕 Simple time types with arithmetic on timespec and timeval

> #### Add another constituent to the amalgamation
>
> ``` bash
> mulle-sde dependency add --amalgamated \
>                          --fetchoptions "clibmode=copy" \
>                          --address src/mulle-container-debug \
>                          clib:mulle-c/mulle-container-debug
> ```
>
> Then edit `mulle-core.h` and add the envelope header to the others.
>


## Add

There are various methods how to get mulle-core into your project.
One common denominator is that you will
`#include <mulle-core/mulle-core.h>` in your sources and link
with `-lmulle-core`.


### Add as a dependency with mulle-sde

Use [mulle-sde](https://mulle-sde.github.io/) to add mulle-core to your project:

``` sh
mulle-sde add github:mulle-core/mulle-core
```

This library does not include [mulle-atinit](//github.com/mulle-core/mulle-atinit)
and [mulle-atexit](//github.com/mulle-core/mulle-atexit) and
[mulle-testallocator](//github.com/mulle-core/mulle-testallocator). If you
add these libraries, it is important that mulle-core is added before them.




### Add as subproject with cmake

Add mulle-core to your `CMakeLists.txt` with
[FetchContent](https://cmake.org/cmake/help/latest/module/FetchContent.html):

``` cmake
include( FetchContent)

set( MULLE__CORE_TAG "master" CACHE STRING "branch or tag to fetch mulle-core from")

FetchContent_Declare( MULLE__CORE
   GIT_REPOSITORY https://github.com/mulle-core/mulle-core.git
   GIT_TAG        "${MULLE__CORE_TAG}")
FetchContent_MakeAvailable( MULLE__CORE)

target_link_libraries( ${PROJECT_NAME} PRIVATE mulle-core)
```


## Install

Use [mulle-sde](https://mulle-sde.github.io/) to build and install mulle-core and all dependencies:

``` sh
mulle-sde install --prefix /usr/local \
   https://github.com/mulle-core/mulle-core/archive/latest.tar.gz
```

### Manual Installation

Download the latest [tar](https://github.com/mulle-core/mulle-core/archive/refs/tags/latest.tar.gz) or [zip](https://github.com/mulle-core/mulle-core/archive/refs/tags/latest.zip) archive and unpack it.

Install **mulle-core** into `/usr/local` with [cmake](https://cmake.org):

``` sh
PREFIX_DIR="/usr/local"
cmake -B build                               \
      -DMULLE_SDK_PATH="${PREFIX_DIR}"       \
      -DCMAKE_INSTALL_PREFIX="${PREFIX_DIR}" \
      -DCMAKE_PREFIX_PATH="${PREFIX_DIR}"    \
      -DCMAKE_BUILD_TYPE=Release &&
cmake --build build --config Release &&
cmake --install build --config Release
```

## Author

[Nat!](https://mulle-kybernetik.com/weblog) for Mulle kybernetiK  



