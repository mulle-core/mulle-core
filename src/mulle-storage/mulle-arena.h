//
//  mulle-arena.h
//  mulle-storage
//
//  Copyright (c) 2026 Nat! - Mulle kybernetiK.
//  All rights reserved.
//
//
//  Redistribution and use in source and binary forms, with or without
//  modification, are permitted provided that the following conditions are met:
//
//  Redistributions of source code must retain the above copyright notice, this
//  list of conditions and the following disclaimer.
//
//  Redistributions in binary form must reproduce the above copyright notice,
//  this list of conditions and the following disclaimer in the documentation
//  and/or other materials provided with the distribution.
//
//  Neither the name of Mulle kybernetiK nor the names of its contributors
//  may be used to endorse or promote products derived from this software
//  without specific prior written permission.
//
//  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
//  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
//  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
//  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
//  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
//  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
//  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
//  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
//  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
//  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
//  POSSIBILITY OF SUCH DAMAGE.
//
#ifndef mulle_arena_h__
#define mulle_arena_h__

#include "include.h"

#include <stdint.h>
#include <stddef.h>
#include <stdalign.h>
#include <string.h>


//
// A bump/arena allocator for variable-sized allocations.
// Individual allocations cannot be freed. All memory is released at once
// via `_mulle_arena_done` or rewound with `_mulle_arena_reset`.
//
// mulle_arena "subclasses" mulle_allocator via MULLE_ALLOCATOR_BASE, so you
// can cast `(struct mulle_allocator *) &arena` and pass it to anything that
// uses the mulle_allocator protocol.
//
// Semantics when used as a mulle_allocator:
//   calloc       - bump allocate + zero
//   reallocarray - if block is NULL, this is malloc (bump allocate)
//                  if block is the last allocation, extend in place if possible
//                  otherwise allocate new + memcpy (old space is abandoned)
//   free         - no-op (memory reclaimed only on done/reset)
//
// Oversized allocations (larger than page_size) get their own dedicated page.
//
// Fixed-capacity (static) arena:
//   Initialize with `_mulle_arena_init_fixed` to preallocate one page of an
//   exact byte budget and never grow. Allocate from it with
//   `_mulle_arena_try_alloc`, which returns NULL when the request does not
//   fit (alignment padding counts against the budget) instead of growing. The
//   fatal `_mulle_arena_alloc` path and the allocator interface still abort on
//   exhaustion. `_rewind`/non-freeing `_reset_*` keep and zero the single page;
//   a freeing reset frees it and the next allocation reallocates it lazily.
//
struct mulle_arena
{
   MULLE_ALLOCATOR_BASE;
   struct mulle_allocator       *_allocator;   // backs page allocation (never NULL)
   struct mulle__pointerarray   _pages;
   char                         *_current;
   char                         *_sentinel;
   char                         *_last;       // start of last allocation (for reallocarray)
   size_t                       _page_size;
   size_t                       _page_index;  // index of current page in _pages
   size_t                       *_used;       // per-page high-water bytes
   size_t                       _used_cap;
   size_t                       _capacity;    // fixed-mode byte budget, 0 = growing
   int                          _fixed;       // no growth, single page
};


// forward declarations of vtable functions
static void   *_mulle_arena_calloc_v( size_t n, size_t size, struct mulle_allocator *allocator);
static void   *_mulle_arena_reallocarray_v( void *block, size_t n, size_t size, struct mulle_allocator *allocator);
static void    _mulle_arena_free_v( void *block, struct mulle_allocator *allocator);


static inline char *
   _mulle_arena_align_pointer( char *p, unsigned int alignment)
{
   uintptr_t   mask;

   mask = (uintptr_t) alignment - 1;
   return( (char *) (((uintptr_t) p + mask) & ~mask));
}


//
// Allocate a new page. If `min_size` exceeds page_size, allocate an
// oversized page that fits exactly.
//
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_arena_new_page( struct mulle_arena *arena, size_t min_size)
{
   size_t                actual_size;
   size_t                n;
   char                  *page;
   struct mulle_allocator *a;

   actual_size = arena->_page_size;
   a           = arena->_allocator;

   // if we have pre-existing pages from a previous cycle (kept on reset),
   // advance into the next one instead of allocating
   n = _mulle__pointerarray_get_count( &arena->_pages);
   if( min_size <= actual_size && arena->_page_index + 1 < n)
   {
      size_t   used;

      arena->_page_index++;
      page = _mulle__pointerarray_get( &arena->_pages, arena->_page_index);
      /* reclaimed page may hold poison/stale data; clear only the portion
       * that was actually used so that _mulle_arena_calloc (== alloc) keeps
       * its zeroed-memory guarantee without touching the whole page */
      used = (arena->_page_index < arena->_used_cap) ? arena->_used[ arena->_page_index] : 0;
      if( used)
      {
         memset( page, 0, used);
         arena->_used[ arena->_page_index] = 0;
      }
      arena->_current  = page;
      arena->_sentinel = page + actual_size;
      return( page);
   }

   // allocate a fresh page (oversized if needed)
   if( min_size > actual_size)
      actual_size = min_size;

   page = _mulle_allocator_calloc( a, 1, actual_size);
   _mulle__pointerarray_add( &arena->_pages, page, a);
   arena->_page_index = _mulle__pointerarray_get_count( &arena->_pages) - 1;

   /* make room for a per-page high-water entry */
   if( arena->_page_index >= arena->_used_cap)
   {
      size_t   newcap;
      size_t   *grown;

      newcap = arena->_used_cap ? arena->_used_cap * 2 : 8;
      while( newcap <= arena->_page_index)
         newcap *= 2;
      grown = _mulle_allocator_realloc( a, arena->_used,
                                        newcap * sizeof( size_t));
      memset( &grown[ arena->_used_cap], 0,
              (newcap - arena->_used_cap) * sizeof( size_t));
      arena->_used     = grown;
      arena->_used_cap = newcap;
   }

   arena->_current  = page;
   arena->_sentinel = page + actual_size;
   return( page);
}


/**
 * Initialize the arena with the given page size.
 *
 * @param arena      The arena to initialize.
 * @param page_size  Size of each allocation page. A larger value means fewer
 *                   system allocations but higher memory overhead.  Pass 0
 *                   for a sensible default (4096).
 * @param allocator  Backing allocator for pages and bookkeeping. NULL selects
 *                   the default allocator. Its `fail` handler (or
 *                   `mulle_allocation_fail` if it has none) is used to abort
 *                   on allocation failure; the arena never returns NULL from
 *                   an allocation.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_init( struct mulle_arena *arena,
                      size_t page_size,
                      struct mulle_allocator *allocator)
{
   if( ! page_size)
      page_size = 4096;
   if( ! allocator)
      allocator = &mulle_allocator_default;

   memset( arena, 0, sizeof( *arena));

   arena->calloc       = _mulle_arena_calloc_v;
   arena->reallocarray = _mulle_arena_reallocarray_v;
   arena->free         = _mulle_arena_free_v;
   /* A failed backing allocation is routed through this vector, which must
    * not return. Inherit the backing allocator's handler when it has one. */
   arena->fail         = allocator->fail ? allocator->fail
                                         : mulle_allocation_fail;
   arena->abafree      = NULL;
   arena->aba          = NULL;

   arena->_allocator = allocator;
   arena->_page_size = page_size;
   _mulle__pointerarray_init( &arena->_pages, 8, allocator);
}


/**
 * Initialize the arena as a fixed-capacity (static) arena.
 *
 * One single page of exactly `capacity` usable bytes is allocated once and the
 * arena never grows. Allocation that does not fit the remaining space is
 * reported through `_mulle_arena_try_alloc` (returns NULL) rather than by
 * growing. The fatal `_mulle_arena_alloc` path and the allocator interface
 * still abort on exhaustion (via the failure handler), so use
 * `_mulle_arena_try_alloc` when you want to reject a request as an ordinary
 * result.
 *
 * Alignment padding counts against the capacity, so a largish alignment can
 * make a request fail even though its payload alone would fit.
 *
 * `_rewind` and the non-freeing `_reset_*` calls keep and zero the single page;
 * `_reset_keep_pages( arena, 0)` frees it, and the next allocation reallocates
 * it lazily. Pages are always handed out zeroed, exactly as in growing mode.
 *
 * This suits per-frame scratch memory, bounded request buffers and jobs with a
 * hard memory budget.
 *
 * @param arena      The arena to initialize.
 * @param capacity   Usable bytes. Must be greater than 0.
 * @param allocator  Backing allocator for the page. NULL selects the default.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_init_fixed( struct mulle_arena *arena,
                            size_t capacity,
                            struct mulle_allocator *allocator)
{
   char   *page;

   if( ! allocator)
      allocator = &mulle_allocator_default;

   if( ! capacity)
      _mulle_allocator_abort( allocator, NULL, 0);
   if( capacity > (size_t) PTRDIFF_MAX)
      _mulle_allocator_abort( allocator, NULL, capacity);

   memset( arena, 0, sizeof( *arena));

   arena->calloc       = _mulle_arena_calloc_v;
   arena->reallocarray = _mulle_arena_reallocarray_v;
   arena->free         = _mulle_arena_free_v;
   arena->fail         = allocator->fail ? allocator->fail
                                         : mulle_allocation_fail;
   arena->abafree      = NULL;
   arena->aba          = NULL;

   arena->_allocator = allocator;
   arena->_page_size = capacity;
   arena->_capacity  = capacity;
   arena->_fixed     = 1;

   _mulle__pointerarray_init( &arena->_pages, 1, allocator);

   page = _mulle_allocator_calloc( allocator, 1, capacity);
   _mulle__pointerarray_add( &arena->_pages, page, allocator);

   arena->_used     = _mulle_allocator_calloc( allocator, 1, sizeof( size_t));
   arena->_used_cap = 1;

   arena->_current    = page;
   arena->_sentinel   = page + capacity;
   arena->_page_index = 0;
}


/**
 * Finalize the arena, freeing all pages.
 *
 * @param arena  The arena to finalize.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_done( struct mulle_arena *arena)
{
   size_t   i;
   size_t   n;

   n = _mulle__pointerarray_get_count( &arena->_pages);
   for( i = 0; i < n; i++)
      _mulle_allocator_free( arena->_allocator,
                             _mulle__pointerarray_get( &arena->_pages, i));
   _mulle__pointerarray_done( &arena->_pages, arena->_allocator);
   if( arena->_used)
      _mulle_allocator_free( arena->_allocator, arena->_used);
   arena->_used     = NULL;
   arena->_used_cap = 0;
}


/**
 * Reset the arena, keeping `keep_count` pages. Freed pages are returned
 * to the system; kept pages are zeroed (poisoned in DEBUG) for reuse.
 *
 * @param arena       The arena to reset.
 * @param keep_count  Number of pages to retain (0 = free all).
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_reset_keep_pages( struct mulle_arena *arena, size_t keep_count)
{
   size_t   i;
   size_t   n;
   char     *page;

   n = _mulle__pointerarray_get_count( &arena->_pages);
   if( ! n)
      return;

   if( keep_count > n)
      keep_count = n;

   // free pages beyond keep_count
   for( i = keep_count; i < n; i++)
      _mulle_allocator_free( arena->_allocator,
                             _mulle__pointerarray_get( &arena->_pages, i));

   // rebuild the pages array with just the kept pages
   {
      struct mulle__pointerarray   old_pages;

      old_pages = arena->_pages;
      _mulle__pointerarray_init( &arena->_pages, keep_count ? keep_count : 1,
                                 arena->_allocator);
      for( i = 0; i < keep_count; i++)
      {
         page = _mulle__pointerarray_get( &old_pages, i);
         /* Page 0 is handed out immediately as _current and must be zeroed.
          * The remaining kept pages are poisoned now (to catch stale use) and
          * zeroed again when reclaimed in _mulle_arena_new_page, so that
          * _mulle_arena_calloc (== alloc) keeps its zeroed-memory guarantee. */
         if( i == 0)
            memset( page, 0, arena->_page_size);
         else
#if DEBUG
            mulle_memset_uint32( page, 0xDEADDEAD, arena->_page_size);
#else
            memset( page, 0, arena->_page_size);
#endif
         _mulle__pointerarray_add( &arena->_pages, page, arena->_allocator);
      }
      _mulle__pointerarray_done( &old_pages, arena->_allocator);
   }

   if( keep_count)
   {
      page             = _mulle__pointerarray_get( &arena->_pages, 0);
      arena->_current  = page;
      arena->_sentinel = page + arena->_page_size;
   }
   else
   {
      arena->_current  = NULL;
      arena->_sentinel = NULL;
   }
   arena->_last       = NULL;
   arena->_page_index = 0;
   if( arena->_used)
      memset( arena->_used, 0, arena->_used_cap * sizeof( size_t));
}


/**
 * Reset the arena, keeping a percentage of pages.
 *
 * @param arena      The arena to reset.
 * @param percent    Percentage of pages to keep (0-100).
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_reset_keep_percentage( struct mulle_arena *arena,
                                       unsigned int percent)
{
   size_t   n;
   size_t   keep;

   n = _mulle__pointerarray_get_count( &arena->_pages);
   if( percent > 100)
      percent = 100;
   keep = (n * percent + 99) / 100;
   _mulle_arena_reset_keep_pages( arena, keep);
}


/**
 * Reset the arena: free all pages, rewind. Equivalent to
 * `_mulle_arena_reset_keep_pages( arena, 0)`.
 *
 * @param arena  The arena to reset.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_reset( struct mulle_arena *arena)
{
   _mulle_arena_reset_keep_pages( arena, 0);
}


/**
 * Rewind the arena to the beginning, keeping all pages for reuse.
 *
 * Unlike `_mulle_arena_reset`, no page is returned to the system. The first
 * page is zeroed immediately; subsequent pages are zeroed lazily when they
 * are reclaimed via `_mulle_arena_new_page`. This makes it cheap to reclaim
 * a transient working set repeatedly without repeated page allocation.
 *
 * @param arena  The arena to rewind.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_arena_rewind( struct mulle_arena *arena)
{
   size_t   n;
   char     *page;

   n = _mulle__pointerarray_get_count( &arena->_pages);
   if( ! n)
   {
      arena->_current  = NULL;
      arena->_sentinel = NULL;
      arena->_last     = NULL;
      arena->_page_index = 0;
      return;
   }

   page = _mulle__pointerarray_get( &arena->_pages, 0);
   /* Clear only the bytes dirtied since the last clearing, then forget them so
    * the next cycle records fresh usage. Bytes beyond the dirtied prefix were
    * never written since they were last zeroed and are still clean. */
   if( arena->_used_cap && arena->_used[ 0])
   {
      memset( page, 0, arena->_used[ 0]);
      arena->_used[ 0] = 0;
   }

   arena->_current    = page;
   arena->_sentinel   = page + arena->_page_size;
   arena->_last       = NULL;
   arena->_page_index = 0;
}


/**
 * Allocate memory from the arena with the given size and alignment.
 *
 * @param arena      The arena allocator.
 * @param size       Number of bytes to allocate.
 * @param alignment  Required alignment (must be a power of 2, minimum 1).
 * @return Pointer to the allocated memory.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_arena_alloc( struct mulle_arena *arena,
                       size_t size,
                       unsigned int alignment)
{
   char   *aligned;
   char   *end;

   assert( size > 0);
   assert( alignment > 0 && (alignment & (alignment - 1)) == 0);

   aligned = _mulle_arena_align_pointer( arena->_current, alignment);
   end     = aligned + size;

   if( end > arena->_sentinel)
   {
      if( arena->_fixed)
         _mulle_allocator_abort( (struct mulle_allocator *) arena, NULL, size);
      _mulle_arena_new_page( arena, size + alignment - 1);
      aligned = _mulle_arena_align_pointer( arena->_current, alignment);
      end     = aligned + size;
   }

   arena->_current = end;
   arena->_last    = aligned;
   {
      size_t   used;
      size_t   idx;

      idx  = arena->_page_index;
      used = (size_t) (end - (char *) _mulle__pointerarray_get( &arena->_pages, idx));
      if( idx < arena->_used_cap && used > arena->_used[ idx])
         arena->_used[ idx] = used;
   }
   return( aligned);
}


/**
 * Allocate from the arena, returning NULL on failure to fit.
 *
 * This is the rejection-friendly counterpart of `_mulle_arena_alloc` and the
 * natural interface for a fixed-capacity arena: a request that does not fit the
 * remaining space is an ordinary result, not a fatal error.
 *
 * On a growing arena it simply delegates to `_mulle_arena_alloc`, so callers
 * can use it uniformly.
 *
 * @param arena      The arena allocator.
 * @param size       Number of bytes to allocate (> 0).
 * @param alignment  Required alignment (power of two, minimum 1).
 * @return The zeroed block, or NULL if the request is invalid (size 0,
 *         non-power-of-two alignment, overflow) or a fixed arena is exhausted.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_arena_try_alloc( struct mulle_arena *arena,
                           size_t size,
                           unsigned int alignment)
{
   char   *aligned;
   char   *end;
   char   *page;

   if( ! size || ! alignment || (alignment & (alignment - 1)))
      return( NULL);
   if( size > (size_t) PTRDIFF_MAX)
      return( NULL);

   if( ! arena->_fixed)
      return( _mulle_arena_alloc( arena, size, alignment));

   // A freeing reset leaves _current == _sentinel == NULL with the page freed.
   // Reallocate the single page lazily (exclusive access is assumed, as with
   // every other reset/rewind call).
   if( ! arena->_current)
   {
      page = _mulle_allocator_calloc( arena->_allocator, 1, arena->_capacity);
      _mulle__pointerarray_add( &arena->_pages, page, arena->_allocator);
      arena->_current    = page;
      arena->_sentinel   = page + arena->_capacity;
      arena->_page_index = _mulle__pointerarray_get_count( &arena->_pages) - 1;
   }

   aligned = _mulle_arena_align_pointer( arena->_current, alignment);
   end     = aligned + size;

   if( end > arena->_sentinel)
      return( NULL);

   arena->_current = end;
   arena->_last    = aligned;
   {
      size_t   used;
      size_t   idx;

      idx  = arena->_page_index;
      used = (size_t) (end - (char *) _mulle__pointerarray_get( &arena->_pages, idx));
      if( idx < arena->_used_cap && used > arena->_used[ idx])
         arena->_used[ idx] = used;
   }
   return( aligned);
}


/**
 * Allocate zero-initialized memory from the arena.
 *
 * The arena guarantees that all handed out memory is zeroed already: fresh
 * pages come from `calloc`, and pages reclaimed by `_mulle_arena_reset*` are
 * zeroed there (as late as possible, once per page rather than per
 * allocation). So this is identical to `_mulle_arena_alloc` and needs no
 * memset of its own.
 *
 * @param arena      The arena allocator.
 * @param size       Number of bytes to allocate.
 * @param alignment  Required alignment (must be a power of 2, minimum 1).
 * @return Pointer to the allocated and zero-initialized memory.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_arena_calloc( struct mulle_arena *arena,
                        size_t size,
                        unsigned int alignment)
{
   return( _mulle_arena_alloc( arena, size, alignment));
}


/**
 * Attempt to resize the last allocation in place, or allocate new + copy.
 *
 * @param arena     The arena allocator.
 * @param block     Pointer to the previous allocation (or NULL for malloc).
 * @param old_size  Size of the previous allocation (needed for memcpy).
 * @param new_size  Desired new size.
 * @param alignment Required alignment.
 * @return Pointer to the (possibly moved) allocation.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_arena_realloc( struct mulle_arena *arena,
                         void *block,
                         size_t old_size,
                         size_t new_size,
                         unsigned int alignment)
{
   char   *end;
   void   *p;

   if( ! block)
      return( _mulle_arena_alloc( arena, new_size, alignment));

   // if block is the last allocation, try to extend in place
   if( (char *) block == arena->_last)
   {
      end = arena->_last + new_size;
      if( end <= arena->_sentinel)
      {
         /* zero the newly exposed tail so a later alloc that reuses it still
          * sees zeroed memory; preserve the caller's existing old_size bytes */
         if( new_size > old_size)
            memset( (char *) block + old_size, 0, new_size - old_size);
         arena->_current = end;
         return( block);
      }
   }

   // can't extend: allocate new, copy, abandon old
   p = _mulle_arena_alloc( arena, new_size, alignment);
   memcpy( p, block, old_size < new_size ? old_size : new_size);
   return( p);
}


/**
 * Duplicate a block of memory into the arena.
 *
 * @param arena  The arena allocator.
 * @param src    Source memory to copy.
 * @param size   Number of bytes to copy.
 * @return Pointer to the arena-allocated copy.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_arena_memdup( struct mulle_arena *arena,
                        void *src,
                        size_t size)
{
   void   *p;

   p = _mulle_arena_alloc( arena, size, 1);
   memcpy( p, src, size);
   return( p);
}


/**
 * Duplicate a C string into the arena.
 *
 * @param arena  The arena allocator.
 * @param s      The null-terminated string to duplicate.
 * @return Pointer to the arena-allocated copy.
 */
MULLE_C_NONNULL_FIRST
static inline char *
   _mulle_arena_strdup( struct mulle_arena *arena, char *s)
{
   size_t   len;

   len = strlen( s) + 1;
   return( (char *) _mulle_arena_memdup( arena, s, len));
}


/**
 * Get the arena as a mulle_allocator pointer.
 * This is the primary way to pass the arena to code expecting
 * a mulle_allocator.
 *
 * @param arena  The arena.
 * @return The arena cast to mulle_allocator pointer.
 */
MULLE_C_NONNULL_FIRST
static inline struct mulle_allocator *
   _mulle_arena_get_allocator( struct mulle_arena *arena)
{
   return( (struct mulle_allocator *) arena);
}


/**
 * Get the number of pages allocated by the arena.
 *
 * @param arena  The arena allocator.
 * @return The page count.
 */
MULLE_C_NONNULL_FIRST
static inline size_t
   _mulle_arena_get_page_count( struct mulle_arena *arena)
{
   return( _mulle__pointerarray_get_count( &arena->_pages));
}


/**
 * Get the fixed-capacity budget of the arena.
 *
 * @param arena  The arena allocator.
 * @return The usable byte budget of a fixed arena, or 0 for a growing arena.
 */
MULLE_C_NONNULL_FIRST
static inline size_t
   _mulle_arena_get_capacity( struct mulle_arena *arena)
{
   return( arena->_capacity);
}


// --- mulle_allocator vtable implementations ---

//
// Default alignment for allocations made through the mulle_allocator vtable.
// This matches what malloc() guarantees: suitable for any fundamental type.
//
// We can not use `alignof( max_align_t)` directly: MSVC does not declare
// max_align_t in C mode (even with <stddef.h>). Instead take the alignment of
// a union of the widest fundamental types, which yields the same value as
// max_align_t on every ABI (e.g. 16 on the x86-64 System V ABI where
// long double is 16-aligned, 8 on Windows x64 where long double == double).
//
union mulle_arena_max_align
{
   long long        _ll;
   long double      _ld;
   void            *_p;
   void           (*_fp)( void);
};

#define MULLE_ARENA_DEFAULT_ALIGNMENT   alignof( union mulle_arena_max_align)


//
// Vtable alloc: stores the allocation size at ((size_t *) user)[-1].
//
// Layout:  ... [size_t: size][user data (size bytes)]
//                            ^ returned pointer, aligned to max_align_t
//
// The arena's _current pointer is kept at offset (alignment - sizeof(size_t))
// relative to alignment boundaries. This way writing sizeof(size_t) bytes
// advances _current to an aligned position — no wasted padding per alloc.
//
static inline void *
   _mulle_arena_alloc_with_size_header( struct mulle_arena *arena, size_t size)
{
   char     *user;
   char     *end;
   size_t   total;

   total = sizeof( size_t) + size;
   user  = arena->_current + sizeof( size_t);
   end   = user + size;

   if( end > arena->_sentinel || ! arena->_sentinel)
   {
      if( arena->_fixed)
         _mulle_allocator_abort( (struct mulle_allocator *) arena, NULL, size);
      _mulle_arena_new_page( arena, total + (MULLE_ARENA_DEFAULT_ALIGNMENT - sizeof( size_t)));
      // offset _current so that + sizeof(size_t) is aligned
      arena->_current = arena->_current + (MULLE_ARENA_DEFAULT_ALIGNMENT - sizeof( size_t));
      user = arena->_current + sizeof( size_t);
      end  = user + size;
   }

   ((size_t *) user)[ -1] = size;
   arena->_current = _mulle_arena_align_pointer( end, MULLE_ARENA_DEFAULT_ALIGNMENT);
   arena->_current = arena->_current - sizeof( size_t);  // prep for next header
   arena->_last    = user - sizeof( size_t);  // raw start for last-alloc detection
   return( user);
}


//
// The vtable reallocarray: handles allocarray (block==NULL) and reallocarray.
// All blocks allocated through this vtable have a size header at
// ((size_t *) block)[-1], so we always know the old size.
//
// The vector is trusted to validate n/size: a zero count/size and an
// overflowing product are programmer errors and are routed through `fail`.
//
static inline void *
   _mulle_arena_reallocarray_v( void *block,
                                size_t n,
                                size_t size,
                                struct mulle_allocator *allocator)
{
   struct mulle_arena   *arena = (struct mulle_arena *) allocator;
   char                 *raw;
   char                 *end;
   size_t               total;
   size_t               old_size;
   void                 *p;

   if( ! n || ! size)
      _mulle_allocator_abort( allocator, block, 0);

   total = mulle_allocator_size_multiply( allocator, n, size);

   if( ! block)
      return( _mulle_arena_alloc_with_size_header( arena, total));

   old_size = ((size_t *) block)[ -1];
   raw      = (char *) block - sizeof( size_t);

   // if this is the last allocation, try to extend in place
   if( raw == arena->_last)
   {
      end = (char *) block + total;
      if( end <= arena->_sentinel)
      {
         arena->_current = _mulle_arena_align_pointer( end, MULLE_ARENA_DEFAULT_ALIGNMENT);
         arena->_current = arena->_current - sizeof( size_t);
         ((size_t *) block)[ -1] = total;
         return( block);
      }
   }

   // allocate new, copy old data
   p = _mulle_arena_alloc_with_size_header( arena, total);
   memcpy( p, block, old_size < total ? old_size : total);
   return( p);
}


static inline void *
   _mulle_arena_calloc_v( size_t n, size_t size, struct mulle_allocator *allocator)
{
   struct mulle_arena   *arena = (struct mulle_arena *) allocator;
   size_t               total;
   void                 *p;

   if( ! n || ! size)
      _mulle_allocator_abort( allocator, NULL, 0);

   total = mulle_allocator_size_multiply( allocator, n, size);
   // _mulle_arena_alloc* returns zeroed memory (see _mulle_arena_calloc)
   p     = _mulle_arena_alloc_with_size_header( arena, total);
   return( p);
}


static inline void
   _mulle_arena_free_v( void *block, struct mulle_allocator *allocator)
{
   struct mulle_arena   *arena = (struct mulle_arena *) allocator;
   char                 *raw;

   if( ! block)
      return;

   raw = (char *) block - sizeof( size_t);

   if( raw == arena->_last)
   {
      size_t   size;

      /* Zero the whole freed block (through its trailing bytes, not just up to
       * _current, which trails the end by the next-header reserve), so a later
       * alloc that reuses it sees zeroed memory. The vtable allocation layout
       * stores the size at block[-1]. */
      size = ((size_t *) block)[ -1];
      memset( raw, 0, (size_t) ((char *) block + size - raw));
      arena->_current = raw;
      arena->_last    = NULL;
   }
   // else: no-op, reclaimed on done/reset
}


// --- NULL-safe wrappers ---


static inline void
   mulle_arena_init( struct mulle_arena *arena,
                     size_t page_size,
                     struct mulle_allocator *allocator)
{
   if( ! arena)
      return;
   _mulle_arena_init( arena, page_size, allocator);
}


static inline void
   mulle_arena_init_fixed( struct mulle_arena *arena,
                           size_t capacity,
                           struct mulle_allocator *allocator)
{
   if( ! arena)
      return;
   _mulle_arena_init_fixed( arena, capacity, allocator);
}


static inline void
   mulle_arena_done( struct mulle_arena *arena)
{
   if( ! arena)
      return;
   _mulle_arena_done( arena);
}


static inline void
   mulle_arena_reset( struct mulle_arena *arena)
{
   if( ! arena)
      return;
   _mulle_arena_reset( arena);
}


static inline void
   mulle_arena_reset_keep_pages( struct mulle_arena *arena, size_t keep_count)
{
   if( ! arena)
      return;
   _mulle_arena_reset_keep_pages( arena, keep_count);
}


static inline void
   mulle_arena_reset_keep_percentage( struct mulle_arena *arena,
                                      unsigned int percent)
{
   if( ! arena)
      return;
   _mulle_arena_reset_keep_percentage( arena, percent);
}


static inline void *
   mulle_arena_alloc( struct mulle_arena *arena,
                      size_t size,
                      unsigned int alignment)
{
   if( ! arena || ! size)
      return( NULL);
   return( _mulle_arena_alloc( arena, size, alignment));
}


static inline void *
   mulle_arena_try_alloc( struct mulle_arena *arena,
                          size_t size,
                          unsigned int alignment)
{
   if( ! arena)
      return( NULL);
   return( _mulle_arena_try_alloc( arena, size, alignment));
}


static inline void *
   mulle_arena_calloc( struct mulle_arena *arena,
                       size_t size,
                       unsigned int alignment)
{
   if( ! arena || ! size)
      return( NULL);
   return( _mulle_arena_calloc( arena, size, alignment));
}


static inline void *
   mulle_arena_memdup( struct mulle_arena *arena,
                       void *src,
                       size_t size)
{
   if( ! arena || ! src || ! size)
      return( NULL);
   return( _mulle_arena_memdup( arena, src, size));
}


static inline char *
   mulle_arena_strdup( struct mulle_arena *arena, char *s)
{
   if( ! arena || ! s)
      return( NULL);
   return( _mulle_arena_strdup( arena, s));
}


static inline struct mulle_allocator *
   mulle_arena_get_allocator( struct mulle_arena *arena)
{
   return( arena ? (struct mulle_allocator *) arena : NULL);
}


static inline size_t
   mulle_arena_get_page_count( struct mulle_arena *arena)
{
   return( arena ? _mulle_arena_get_page_count( arena) : 0);
}


static inline size_t
   mulle_arena_get_capacity( struct mulle_arena *arena)
{
   return( arena ? _mulle_arena_get_capacity( arena) : 0);
}


#endif
