//
//  mulle-slab.h
//  mulle-slab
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
#ifndef mulle_slab_h__
#define mulle_slab_h__

#include "include.h"

#include <stdint.h>
#include <stddef.h>
#include <stdalign.h>
#include <string.h>


//
// The concurrent sibling of mulle_arena. Alloc/calloc and the allocator
// vectors may be called concurrently; the caller still owns synchronization
// of the contents of individual blocks. Init/done/reset/rewind require
// exclusive access, including no outstanding users of the old allocations.
//
// _active publishes one fully initialized page descriptor. Its capacity and
// storage address are immutable until an exclusive reset. Reservations CAS
// that page's own bump pointer, so bounds from different pages cannot mix.
// Pages remain alive even after a successor becomes active: a delayed thread
// may safely finish a reservation on its captured page.
//
// Within-page reservations are lock-free, not wait-free (CAS may retry).
// Growth is mutex-serialized and may call the backing allocator. Therefore
// the allocator as a whole is blocking. No growth lock or bookkeeping writes
// occur on the fast path. free is a wait-free no-op; realloc allocates
// new storage and copies min(old_size, new_size), abandoning the old block.
//
// Pages are zeroed on allocation or reuse, preserving calloc semantics. Kept
// pages are reused with their actual capacities, including oversized pages.
// mulle_aba_init/register are required for the concurrent page directory;
// custom backing allocators must have an ABA reclaimer installed.
//
// A fixed-capacity arena owns exactly one page and never grows. There is no
// growth mutex and no page directory: the descriptor and its storage are
// allocated at init and, after a freeing reset, by the first allocation, which
// publishes a replacement with a CAS on _active. Every allocation is a pure CAS
// reservation, so the arena is lock-free for its whole lifetime. A request that
// does not fit makes _mulle_slab_try_alloc return NULL and makes
// _mulle_slab_alloc abort; the allocator interface aborts as well.
//
struct _mulle_slabpage
{
   mulle_atomic_pointer_t   _current;
   size_t                   _capacity;
   // the storage follows this descriptor in the same allocation
};


struct mulle_slab
{
   // First member: the vtable functions recover the slab from the allocator
   // pointer with a plain cast. This is a real mulle_allocator object, so
   // `_mulle_slab_as_allocator` can hand out its address directly.
   struct mulle_allocator                allocator;
   mulle_atomic_pointer_t                _active;     // stable page descriptor
   mulle_thread_mutex_t                  _grow_lock;  // only for page growth
   struct mulle_allocator                *_allocator;  // backing allocator
   size_t                                _page_size;
   struct mulle_concurrent_pointerarray  _pages;
   size_t                                _page_index;  // page being handed out
   int                                   _fixed;       // no growth, no _pages
};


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
union mulle_slab_max_align
{
   long long        _ll;
   long double      _ld;
   void            *_p;
   void           (*_fp)( void);
};

#define MULLE_SLAB_DEFAULT_ALIGNMENT   alignof( union mulle_slab_max_align)


// forward declarations of vtable functions
static void   *_mulle_slab_calloc_v( size_t n, size_t size,
                                                 struct mulle_allocator *allocator);
static void   *_mulle_slab_reallocarray_v( void *block, size_t n, size_t size,
                                                       struct mulle_allocator *allocator);
static void    _mulle_slab_free_v( void *block,
                                               struct mulle_allocator *allocator);

static void    _mulle_slab_rewind( struct mulle_slab *arena);


// Named scheduling points for deterministic interleaving tests. No overhead
// in normal builds. See test/10-operations/interleaving.c.
enum
{
   MULLE_SLAB_RACE_PAGE = 1,
   MULLE_SLAB_RACE_CURRENT,
   MULLE_SLAB_RACE_RESERVE,
   MULLE_SLAB_RACE_RESERVED,
   MULLE_SLAB_RACE_GROW,
   MULLE_SLAB_RACE_GROW_LOCKED,
   MULLE_SLAB_RACE_PUBLISH,
   MULLE_SLAB_RACE_PUBLISHED
};

#ifndef mulle_slab_race_point
# define mulle_slab_race_point( site)   ((void) 0)
#endif


// NULL means this page cannot satisfy the request. All pointer arithmetic is
// confined to this page; test remaining space before constructing the end.
static inline void *
   _mulle_slabpage_try_alloc( struct _mulle_slabpage *page,
                              size_t size,
                              unsigned int alignment)
{
   char     *aligned;
   char     *current;
   char     *end;
   char     *sentinel;
   size_t   padding;
   size_t   remaining;

   if( ! page)
      return( NULL);

   sentinel = (char *) (page + 1) + page->_capacity;
   current  = _mulle_atomic_pointer_read( &page->_current);
   for( ;;)
   {
      mulle_slab_race_point( MULLE_SLAB_RACE_CURRENT);
      remaining = (size_t) (sentinel - current);
      padding   = (-(uintptr_t) current) & ((uintptr_t) alignment - 1);
      if( padding > remaining || size > remaining - padding)
         return( NULL);

      aligned = current + padding;
      end     = aligned + size;
      mulle_slab_race_point( MULLE_SLAB_RACE_RESERVE);
      if( _mulle_atomic_pointer_cas( &page->_current, end, current))
      {
         mulle_slab_race_point( MULLE_SLAB_RACE_RESERVED);
         return( aligned);
      }
      current = _mulle_atomic_pointer_read( &page->_current);
   }
}


//
// Prepare a fresh or retained page under _grow_lock. Retained pages beyond
// _page_index have not been published in this cycle; no concurrent reader can
// hold them. The caller reserves its block before publishing _active.
//
// Known limitation, not fixed yet: the scan starts at _page_index + 1, so a
// retained page that was skipped because it was too small for an earlier,
// larger request is never reconsidered in this cycle. With retained pages of
// page 0 = 64K, page 1 = 64K, page 2 = 1M, an allocation of 128K skips page 1,
// takes page 2 and sets _page_index to 2; a later 1K request that needs growth
// scans from 3 and allocates a fresh page while page 1 still has its full
// capacity. Only _rewind or _reset_keep_pages (which rebuild the page
// directory) bring such a page back. This wastes retained capacity; it never
// hands out wrong memory.
//
// A fix must decouple the cursor from the publication boundary: _page_index is
// also the threshold above which retained pages are guaranteed unpublished (so
// this function may zero them). Re-taking a skipped page would move the cursor
// back, and the next scan would then zero a page above it that was already
// published and may still be reserved in by a delayed allocator. A correct
// implementation needs a "published this cycle" marker (bitmap or separate
// high-water mark) and a first-fit scan over unpublished pages.
//
MULLE_C_NONNULL_FIRST
static inline struct _mulle_slabpage *
   _mulle_slab_new_page_locked( struct mulle_slab *arena,
                                            size_t min_size)
{
   size_t                               actual_size;
   size_t                               i;
   size_t                               n;
   struct _mulle_slabpage   *page;

   actual_size = arena->_page_size;
   if( min_size > actual_size)
      actual_size = min_size;

   n = _mulle_concurrent_pointerarray_get_count( &arena->_pages);

   for( i = arena->_page_index + 1; i < n; i++)
   {
      page = _mulle_concurrent_pointerarray_get( &arena->_pages, (unsigned int) i);
      if( page->_capacity < min_size)
         continue;
      memset( page + 1, 0, page->_capacity);
      _mulle_atomic_pointer_write( &page->_current, page + 1);
      arena->_page_index = i;
      return( page);
   }

   // The public allocation path has checked min_size and the default size.
   page = _mulle_allocator_calloc( arena->_allocator, 1, sizeof( *page) + actual_size);
   page->_capacity = actual_size;
   _mulle_atomic_pointer_write( &page->_current, page + 1);
   _mulle_concurrent_pointerarray_add( &arena->_pages, page);
   arena->_page_index = _mulle_concurrent_pointerarray_get_count( &arena->_pages) - 1;
   return( page);
}


//
// Publish the single page of a fixed-capacity arena without taking a lock.
// Called at init and by the first allocation after a freeing reset, when
// _active is NULL. The page is private until the CAS succeeds: a losing
// allocator frees it again, and because no reader can ever have observed it
// this needs no ABA reclaimer.
//
MULLE_C_NONNULL_FIRST
static inline struct _mulle_slabpage *
   _mulle_slab_new_fixed_page( struct mulle_slab *arena)
{
   struct _mulle_slabpage   *page;
   struct _mulle_slabpage   *published;

   page = _mulle_allocator_calloc( arena->_allocator, 1,
                                   sizeof( *page) + arena->_page_size);
   page->_capacity = arena->_page_size;
   _mulle_atomic_pointer_write( &page->_current, page + 1);
   mulle_slab_race_point( MULLE_SLAB_RACE_PUBLISH);

   published = page;
   if( ! _mulle_atomic_pointer_cas( &arena->_active, page, NULL))
   {
      _mulle_allocator_free( arena->_allocator, page);
      published = _mulle_atomic_pointer_read( &arena->_active);
   }
   else
      mulle_slab_race_point( MULLE_SLAB_RACE_PUBLISHED);
   return( published);
}


/**
 * Initialize the concurrent arena.
 *
 * @param arena      The arena to initialize.
 * @param page_size  Size of each allocation page. Pass 0 for a sensible
 *                   default (4096).
 * @param allocator  Backing allocator for pages and bookkeeping. NULL selects
 *                   the default allocator. Its `fail` handler (or
 *                   `mulle_allocation_fail` if it has none) is used to abort
 *                   on allocation failure; the arena never returns NULL from
 *                   an allocation.
 *
 * The backing allocator must support concurrent use if shared elsewhere.
 * mulle_aba_init() must have been called before this.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_init( struct mulle_slab *arena,
                                 size_t page_size,
                                 struct mulle_allocator *allocator)
{
   if( ! page_size)
      page_size = 4096;
   if( ! allocator)
      allocator = &mulle_allocator_default;

   memset( arena, 0, sizeof( *arena));

   arena->allocator.calloc       = _mulle_slab_calloc_v;
   arena->allocator.reallocarray = _mulle_slab_reallocarray_v;
   arena->allocator.free         = _mulle_slab_free_v;
   /* A failed backing allocation is routed through this vector, which must
    * not return. Inherit the backing allocator's handler when it has one. */
   arena->allocator.fail         = allocator->fail ? allocator->fail
                                         : mulle_allocation_fail;
   arena->allocator.abafree      = allocator->abafree ? allocator->abafree
                                                     : mulle_allocator_no_aba_abort;
   arena->allocator.aba          = allocator->aba;

   if( page_size > (size_t) PTRDIFF_MAX - sizeof( struct _mulle_slabpage))
      _mulle_allocator_abort( &arena->allocator, NULL, page_size);

   arena->_allocator = allocator;
   arena->_page_size = page_size;
   arena->_fixed     = 0;

   _mulle_concurrent_pointerarray_init( &arena->_pages, 8, allocator);
   if( mulle_thread_mutex_init( &arena->_grow_lock))
      _mulle_allocator_abort( &arena->allocator, NULL, page_size);

   // start empty - first alloc triggers growth
   _mulle_atomic_pointer_write( &arena->_active, NULL);
}


/**
 * Initialize a fixed-capacity concurrent arena.
 *
 * One page of exactly `capacity` bytes (plus its descriptor) is allocated up
 * front. The arena never grows: while the page exists it takes no lock and
 * never touches the backing allocator again until `_mulle_slab_done`. A
 * freeing reset drops the page, and the next allocation allocates one
 * replacement and publishes it with a CAS, still without a lock.
 *
 * `_mulle_slab_try_alloc` returns NULL instead of aborting when a request does
 * not fit. `_mulle_slab_alloc` and the allocator interface call the failure
 * handler in that case.
 *
 * Because there is only one immutable page, allocation is a single CAS loop
 * and never takes a lock. There is no page directory, so no ABA reclaimer is
 * needed by the arena itself. This makes it suitable for per-frame scratch
 * space, bounded request buffers, or any job with a known memory budget.
 *
 * @param arena      The arena to initialize.
 * @param capacity   Usable bytes. Must be greater than 0.
 * @param allocator  Backing allocator for the single page. NULL selects the
 *                   default allocator. Its `fail` handler is used if this
 *                   one-time allocation fails. It must be safe to call
 *                   concurrently, because a losing publisher frees its page.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_init_fixed( struct mulle_slab *arena,
                                       size_t capacity,
                                       struct mulle_allocator *allocator)
{
   if( ! capacity)
      _mulle_allocator_abort( allocator, NULL, 0);
   if( capacity > (size_t) PTRDIFF_MAX - sizeof( struct _mulle_slabpage))
      _mulle_allocator_abort( allocator, NULL, capacity);
   if( ! allocator)
      allocator = &mulle_allocator_default;

   memset( arena, 0, sizeof( *arena));

   arena->allocator.calloc       = _mulle_slab_calloc_v;
   arena->allocator.reallocarray = _mulle_slab_reallocarray_v;
   arena->allocator.free         = _mulle_slab_free_v;
   arena->allocator.fail         = allocator->fail ? allocator->fail
                                         : mulle_allocation_fail;
   arena->allocator.abafree      = allocator->abafree ? allocator->abafree
                                                     : mulle_allocator_no_aba_abort;
   arena->allocator.aba          = allocator->aba;

   arena->_allocator  = allocator;
   arena->_page_size  = capacity;
   arena->_page_index = 0;
   arena->_fixed      = 1;

   // _pages and _grow_lock stay zeroed and are never used in fixed mode.
   _mulle_slab_new_fixed_page( arena);
}


/**
 * Finalize the concurrent arena, freeing all pages.
 * Caller must ensure no concurrent access.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_done( struct mulle_slab *arena)
{
   unsigned int   i;
   unsigned int   n;

   if( arena->_fixed)
   {
      _mulle_allocator_free( arena->_allocator,
                             _mulle_atomic_pointer_read( &arena->_active));
      _mulle_atomic_pointer_write( &arena->_active, NULL);
      return;
   }

   n = _mulle_concurrent_pointerarray_get_count( &arena->_pages);
   for( i = 0; i < n; i++)
      _mulle_allocator_free( arena->_allocator,
                             _mulle_concurrent_pointerarray_get( &arena->_pages, i));
   _mulle_atomic_pointer_write( &arena->_active, NULL);
   _mulle_concurrent_pointerarray_done( &arena->_pages);
   mulle_thread_mutex_done( &arena->_grow_lock);
}


/**
 * Check a request before any arithmetic touches it. A valid request has a
 * nonzero size, a power-of-two alignment, and fits, including the alignment
 * slack and the page descriptor, into PTRDIFF_MAX.
 *
 * This runs in release builds too: an invalid alignment once slipped through
 * the assert-only checks and made the growing path allocate a multi-gigabyte
 * page and then return NULL.
 */
static inline int
   _mulle_slab_request_is_valid( size_t size, unsigned int alignment)
{
   if( ! size)
      return( 0);
   if( ! alignment || (alignment & (alignment - 1)))
      return( 0);
   if( size > (size_t) PTRDIFF_MAX - sizeof( struct _mulle_slabpage))
      return( 0);
   if( alignment - 1 > (size_t) PTRDIFF_MAX -
                       sizeof( struct _mulle_slabpage) - size)
      return( 0);
   return( 1);
}


/**
 * Allocate memory from the concurrent arena with the given size and alignment.
 *
 * The fast path CASes the captured page's bump pointer. A stalled thread
 * cannot block reservations by other threads. Growth takes _grow_lock.
 *
 * An invalid request (size 0, non-power-of-two alignment, size overflow)
 * calls the failure handler. It never reaches the page allocator.
 *
 * @param arena      The arena allocator.
 * @param size       Number of bytes to allocate.
 * @param alignment  Required alignment (must be a power of 2, minimum 1).
 * @return Pointer to the allocated (zeroed) memory.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_slab_alloc( struct mulle_slab *arena,
                                  size_t size,
                                  unsigned int alignment)
{
   size_t                               min_size;
   void                                 *p;
   struct _mulle_slabpage   *page;

   if( ! _mulle_slab_request_is_valid( size, alignment))
      _mulle_allocator_abort( &arena->allocator, NULL, size);
   min_size = size + alignment - 1;

   page = _mulle_atomic_pointer_read( &arena->_active);
   mulle_slab_race_point( MULLE_SLAB_RACE_PAGE);
   p = _mulle_slabpage_try_alloc( page, size, alignment);
   if( p)
      return( p);

   if( arena->_fixed)
   {
      // Fixed mode: one immutable page, published at init or by the first
      // allocation after a freeing reset. Publication is a CAS on _active, so
      // no lock is ever taken; a losing allocator frees its private page.
      if( ! page)
         page = _mulle_slab_new_fixed_page( arena);
      p = _mulle_slabpage_try_alloc( page, size, alignment);
      if( p)
         return( p);
      _mulle_allocator_abort( &arena->allocator, NULL, size);
   }

   mulle_slab_race_point( MULLE_SLAB_RACE_GROW);
   mulle_thread_mutex_lock( &arena->_grow_lock);
   mulle_slab_race_point( MULLE_SLAB_RACE_GROW_LOCKED);

   // A previous grower may already have made room. Reservations still use CAS:
   // holding the growth lock does not exclude the fast-path allocators.
   page = _mulle_atomic_pointer_read( &arena->_active);
   p    = _mulle_slabpage_try_alloc( page, size, alignment);
   if( ! p)
   {
      page = _mulle_slab_new_page_locked( arena, min_size);
      p    = _mulle_slabpage_try_alloc( page, size, alignment);
      assert( p);
      mulle_slab_race_point( MULLE_SLAB_RACE_PUBLISH);
      _mulle_atomic_pointer_write( &arena->_active, page);
      mulle_slab_race_point( MULLE_SLAB_RACE_PUBLISHED);
   }
   mulle_thread_mutex_unlock( &arena->_grow_lock);
   return( p);
}


/**
 * Allocate zero-initialized memory from the concurrent arena.
 *
 * The arena guarantees that all handed out memory is zeroed already: fresh
 * pages come from `calloc`, and pages reclaimed by `_reset*` are zeroed there.
 * So this is identical to `_mulle_slab_alloc`.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_slab_calloc( struct mulle_slab *arena,
                                   size_t size,
                                   unsigned int alignment)
{
   return( _mulle_slab_alloc( arena, size, alignment));
}


/**
 * Allocate from a fixed-capacity arena, returning NULL on exhaustion.
 *
 * This is the rejection-friendly counterpart of `_mulle_slab_alloc`
 * and the natural interface for a bounded scratch arena: a request that does
 * not fit the remaining space is an ordinary result, not a fatal error. Every
 * allocation, including the first, is a pure CAS reservation and never takes a
 * lock. On a growing arena it simply behaves like `_alloc`, so callers can use
 * it uniformly.
 *
 * Alignment padding is counted against the capacity, so a large alignment can
 * make a request fail even though the payload alone would fit.
 *
 * @return The zeroed block, or NULL if the arena is exhausted (fixed mode) or
 *         the request is invalid (size 0, non-power-of-two alignment).
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_slab_try_alloc( struct mulle_slab *arena,
                          size_t size,
                          unsigned int alignment)
{
   struct _mulle_slabpage   *page;

   if( ! _mulle_slab_request_is_valid( size, alignment))
      return( NULL);

   if( ! arena->_fixed)
      return( _mulle_slab_alloc( arena, size, alignment));

   // A request that cannot fit the fixed capacity must not allocate a page; it
   // can never be satisfied. Check before the lazy reallocation below.
   if( size > arena->_page_size ||
       alignment - 1 > arena->_page_size - size)
      return( NULL);

   // Fixed mode: the page exists after init (or a non-freeing reset). After a
   // freeing reset _active may be NULL; publish a replacement with a CAS, or
   // reuse the one a concurrent peer already published, and retry. Never report
   // exhaustion just because we raced the publication.
   page = _mulle_atomic_pointer_read( &arena->_active);
   if( ! page)
      page = _mulle_slab_new_fixed_page( arena);
   return( _mulle_slabpage_try_alloc( page, size, alignment));
}


/**
 * Attempt to resize an allocation. Because many threads allocate at once there
 * is no meaningful "last allocation" to extend in place, so this always
 * allocates new and copies min(old_size, new_size) bytes.
 * The old block is abandoned and reclaimed on done/reset.
 *
 * @param arena     The arena allocator.
 * @param block     Pointer to the previous allocation (or NULL for malloc).
 * @param old_size  Size of the previous allocation (needed for memcpy).
 * @param new_size  Desired new size. Must be greater than 0; zero calls the
 *                  failure handler, like _mulle_slab_alloc.
 * @param alignment Required alignment.
 * @return Pointer to the (possibly moved) allocation.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_slab_realloc( struct mulle_slab *arena,
                                    void *block,
                                    size_t old_size,
                                    size_t new_size,
                                    unsigned int alignment)
{
   void   *p;

   if( ! block)
      return( _mulle_slab_alloc( arena, new_size, alignment));

   p = _mulle_slab_alloc( arena, new_size, alignment);
   memcpy( p, block, old_size < new_size ? old_size : new_size);
   return( p);
}


/**
 * Duplicate a block of memory into the concurrent arena.
 */
MULLE_C_NONNULL_FIRST
static inline void *
   _mulle_slab_memdup( struct mulle_slab *arena,
                                   const void *src,
                                   size_t size)
{
   void   *p;

   p = _mulle_slab_alloc( arena, size, 1);
   memcpy( p, src, size);
   return( p);
}


/**
 * Duplicate a C string into the concurrent arena.
 */
MULLE_C_NONNULL_FIRST
static inline char *
   _mulle_slab_strdup( struct mulle_slab *arena, const char *s)
{
   size_t   len;

   len = strlen( s) + 1;
   return( (char *) _mulle_slab_memdup( arena, s, len));
}


/**
 * Get the slab's embedded mulle_allocator.
 * The allocator is the first member of the slab, so the vtable functions can
 * recover the slab from the allocator pointer. This is the primary way to pass
 * the slab to code expecting a mulle_allocator.
 */
MULLE_C_NONNULL_FIRST
static inline struct mulle_allocator *
   _mulle_slab_as_allocator( struct mulle_slab *arena)
{
   return( &arena->allocator);
}


/**
 * Get the number of pages allocated by the concurrent arena.
 *
 * A fixed-capacity arena owns one page while `_active` is set. A freeing reset
 * drops that page, so the count is 0 until the next allocation republishes it,
 * which matches the growing arena's behaviour after a reset.
 */
MULLE_C_NONNULL_FIRST
static inline size_t
   _mulle_slab_get_page_count( struct mulle_slab *arena)
{
   if( arena->_fixed)
      return( _mulle_atomic_pointer_read( &arena->_active) ? 1 : 0);
   return( _mulle_concurrent_pointerarray_get_count( &arena->_pages));
}


/**
 * Get the usable byte capacity of a fixed-capacity arena.
 * Returns 0 for a growing arena, which has no fixed budget.
 */
MULLE_C_NONNULL_FIRST
static inline size_t
   _mulle_slab_get_capacity( struct mulle_slab *arena)
{
   return( arena->_fixed ? arena->_page_size : 0);
}


/**
 * Reset the concurrent arena, retaining at most keep_count pages. The first
 * retained page is zeroed now; later pages are zeroed before reuse. Caller must
 * ensure exclusive access (no concurrent allocs or outstanding users of old
 * blocks).
 *
 * A fixed-capacity arena retains its single page when keep_count is non-zero.
 * With keep_count 0 the page is freed; the next allocation that does not fit
 * (any allocation, since the arena is empty) reallocates it.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_reset_keep_pages( struct mulle_slab *arena,
                                             size_t keep_count)
{
   unsigned int                         i;
   unsigned int                         n;
   struct _mulle_slabpage   *page;

   if( arena->_fixed)
   {
      if( ! keep_count)
      {
         _mulle_allocator_free( arena->_allocator,
                                _mulle_atomic_pointer_read( &arena->_active));
         _mulle_atomic_pointer_write( &arena->_active, NULL);
         return;
      }
      _mulle_slab_rewind( arena);
      return;
   }

   n = _mulle_concurrent_pointerarray_get_count( &arena->_pages);
   if( keep_count > n)
      keep_count = n;

   _mulle_atomic_pointer_write( &arena->_active, NULL);

   // free pages beyond keep_count
   for( i = (unsigned int) keep_count; i < n; i++)
      _mulle_allocator_free( arena->_allocator,
                             _mulle_concurrent_pointerarray_get( &arena->_pages, i));

   // rebuild the pages array with just the kept pages
   {
      struct mulle_concurrent_pointerarray   old_pages;

      old_pages = arena->_pages;
      _mulle_concurrent_pointerarray_init( &arena->_pages,
                                           keep_count ? (unsigned int) keep_count : 1,
                                           arena->_allocator);
      for( i = 0; i < keep_count; i++)
      {
         page = _mulle_concurrent_pointerarray_get( &old_pages, i);
         /* Page 0 is handed out immediately as _active and must be zeroed.
          * The remaining kept pages are poisoned now (to catch stale use) and
          * zeroed again when reclaimed in _mulle_slab_new_page_locked,
          * so that calloc keeps its zeroed-memory guarantee. */
         if( i == 0)
         {
            memset( page + 1, 0, page->_capacity);
            _mulle_atomic_pointer_write( &page->_current, page + 1);
         }
         else
         {
#if DEBUG
            mulle_memset_uint32( page + 1, 0xDEADDEAD, page->_capacity);
#endif
         }
         _mulle_concurrent_pointerarray_add( &arena->_pages, page);
      }
      _mulle_concurrent_pointerarray_done( &old_pages);
   }

   if( keep_count)
   {
      page = _mulle_concurrent_pointerarray_get( &arena->_pages, 0);
      _mulle_atomic_pointer_write( &arena->_active, page);
   }
   arena->_page_index = 0;
}


/**
 * Reset the concurrent arena, keeping a percentage of pages.
 * Caller must ensure exclusive access (no concurrent allocs).
 *
 * A fixed-capacity arena either keeps its single page (any percentage > 0) or
 * frees it (percentage 0).
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_reset_keep_percentage( struct mulle_slab *arena,
                                                  unsigned int percent)
{
   size_t   n;
   size_t   keep;

   if( arena->_fixed)
   {
      _mulle_slab_reset_keep_pages( arena, percent ? 1 : 0);
      return;
   }

   n = _mulle_concurrent_pointerarray_get_count( &arena->_pages);
   if( percent > 100)
      percent = 100;
   keep = (n / 100) * percent + ((n % 100) * percent + 99) / 100;
   _mulle_slab_reset_keep_pages( arena, keep);
}


/**
 * Reset the concurrent arena: free all pages, rewind.
 * Caller must ensure exclusive access (no concurrent allocs).
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_reset( struct mulle_slab *arena)
{
   _mulle_slab_reset_keep_pages( arena, 0);
}


/**
 * Rewind the concurrent arena to the beginning, keeping all pages for reuse.
 * Caller must ensure exclusive access (no concurrent allocs).
 *
 * The first page is zeroed immediately; subsequent pages are zeroed lazily
 * when reclaimed via `_mulle_slab_new_page_locked`.
 */
MULLE_C_NONNULL_FIRST
static inline void
   _mulle_slab_rewind( struct mulle_slab *arena)
{
   struct _mulle_slabpage   *page;

   if( arena->_fixed)
   {
      // A freed fixed arena has no page; it stays empty until the next alloc.
      page = _mulle_atomic_pointer_read( &arena->_active);
      if( page)
      {
         memset( page + 1, 0, page->_capacity);
         _mulle_atomic_pointer_write( &page->_current, page + 1);
      }
      return;
   }

   if( ! _mulle_concurrent_pointerarray_get_count( &arena->_pages))
   {
      _mulle_atomic_pointer_write( &arena->_active, NULL);
      arena->_page_index = 0;
      return;
   }

   page = _mulle_concurrent_pointerarray_get( &arena->_pages, 0);
   memset( page + 1, 0, page->_capacity);
   _mulle_atomic_pointer_write( &page->_current, page + 1);

   _mulle_atomic_pointer_write( &arena->_active, page);
   arena->_page_index = 0;
}


// --- mulle_allocator vtable implementations ---

//
// The embedded allocator is the first member of struct mulle_slab, so an
// allocator pointer is also a pointer to the containing slab. The vtable
// functions cast it back and must only be used with allocators obtained from
// _mulle_slab_as_allocator.
//

//
// Vtable alloc: stores the allocation size at ((size_t *) user)[-1].
//
// Layout:  ... [size_t: size][user data (size bytes)]
//                            ^ returned pointer, aligned to max_align_t
//
// Reserve a whole alignment-rounded header followed by the payload. The raw
// reservation is max-aligned, so user is too; direct and vtable allocations
// may be freely interleaved. Only reallocarray needs to read the stored size.
//
static inline void *
   _mulle_slab_alloc_with_size_header( struct mulle_slab *arena,
                                                   size_t size)
{
   char     *raw;
   char     *user;
   size_t   header_size;
   size_t   total;

   header_size = (sizeof( size_t) + MULLE_SLAB_DEFAULT_ALIGNMENT - 1) &
                    ~((size_t) MULLE_SLAB_DEFAULT_ALIGNMENT - 1);
   total = mulle_allocator_size_add( &arena->allocator, header_size, size);
   raw   = _mulle_slab_alloc( arena, total,
                                          MULLE_SLAB_DEFAULT_ALIGNMENT);
   user  = raw + header_size;
   ((size_t *) user)[ -1] = size;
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
   _mulle_slab_reallocarray_v( void *block,
                                           size_t n,
                                           size_t size,
                                           struct mulle_allocator *allocator)
{
   struct mulle_slab   *arena = (struct mulle_slab *) allocator;
   size_t                          total;
   size_t                          old_size;
   void                            *p;

   if( ! n || ! size)
      _mulle_allocator_abort( allocator, block, 0);

   total = mulle_allocator_size_multiply( allocator, n, size);

   if( ! block)
      return( _mulle_slab_alloc_with_size_header( arena, total));

   old_size = ((size_t *) block)[ -1];

   // No in-place growth: with many threads there is no single last allocation
   // and rollback would not be wait-free. Always allocate new and copy.
   p = _mulle_slab_alloc_with_size_header( arena, total);
   memcpy( p, block, old_size < total ? old_size : total);
   return( p);
}


static inline void *
   _mulle_slab_calloc_v( size_t n, size_t size,
                                     struct mulle_allocator *allocator)
{
   struct mulle_slab   *arena = (struct mulle_slab *) allocator;
   size_t                          total;

   if( ! n || ! size)
      _mulle_allocator_abort( allocator, NULL, 0);

   total = mulle_allocator_size_multiply( allocator, n, size);
   // _mulle_slab_alloc returns zeroed memory (see calloc)
   return( _mulle_slab_alloc_with_size_header( arena, total));
}


//
// free is a wait-free no-op. The single-threaded arena rolls back _current when
// the freed block is the last allocation; concurrently another thread may have
// already bumped past it, so a rollback would hand out overlapping memory.
// Everything is reclaimed on done/reset.
//
static inline void
   _mulle_slab_free_v( void *block, struct mulle_allocator *allocator)
{
   (void) block;
   (void) allocator;
}


// --- NULL-safe wrappers ---


static inline void
   mulle_slab_init( struct mulle_slab *arena,
                                size_t page_size,
                                struct mulle_allocator *allocator)
{
   if( ! arena)
      return;
   _mulle_slab_init( arena, page_size, allocator);
}


static inline void
   mulle_slab_done( struct mulle_slab *arena)
{
   if( ! arena)
      return;
   _mulle_slab_done( arena);
}


static inline void
   mulle_slab_reset( struct mulle_slab *arena)
{
   if( ! arena)
      return;
   _mulle_slab_reset( arena);
}


static inline void
   mulle_slab_reset_keep_pages( struct mulle_slab *arena,
                                            size_t keep_count)
{
   if( ! arena)
      return;
   _mulle_slab_reset_keep_pages( arena, keep_count);
}


static inline void
   mulle_slab_reset_keep_percentage( struct mulle_slab *arena,
                                                 unsigned int percent)
{
   if( ! arena)
      return;
   _mulle_slab_reset_keep_percentage( arena, percent);
}


static inline void
   mulle_slab_rewind( struct mulle_slab *arena)
{
   if( ! arena)
      return;
   _mulle_slab_rewind( arena);
}


static inline void *
   mulle_slab_alloc( struct mulle_slab *arena,
                                 size_t size,
                                 unsigned int alignment)
{
   if( ! arena || ! size)
      return( NULL);
   return( _mulle_slab_alloc( arena, size, alignment));
}


static inline void *
   mulle_slab_calloc( struct mulle_slab *arena,
                                  size_t size,
                                  unsigned int alignment)
{
   if( ! arena || ! size)
      return( NULL);
   return( _mulle_slab_calloc( arena, size, alignment));
}


// NULL-safe realloc. The internal _mulle_slab_realloc treats new_size 0 as a
// programming error and calls the failure handler; this wrapper rejects it
// instead and leaves the old block untouched, like mulle_slab_alloc does for
// size 0.
static inline void *
   mulle_slab_realloc( struct mulle_slab *arena,
                                  void *block,
                                  size_t old_size,
                                  size_t new_size,
                                  unsigned int alignment)
{
   if( ! arena || ! new_size)
      return( NULL);
   return( _mulle_slab_realloc( arena, block, old_size, new_size, alignment));
}


static inline void *
   mulle_slab_memdup( struct mulle_slab *arena,
                                  const void *src,
                                  size_t size)
{
   if( ! arena || ! src || ! size)
      return( NULL);
   return( _mulle_slab_memdup( arena, src, size));
}


static inline char *
   mulle_slab_strdup( struct mulle_slab *arena, const char *s)
{
   if( ! arena || ! s)
      return( NULL);
   return( _mulle_slab_strdup( arena, s));
}


static inline struct mulle_allocator *
   mulle_slab_as_allocator( struct mulle_slab *arena)
{
   return( arena ? &arena->allocator : NULL);
}


static inline size_t
   mulle_slab_get_page_count( struct mulle_slab *arena)
{
   return( arena ? _mulle_slab_get_page_count( arena) : 0);
}


static inline size_t
   mulle_slab_get_capacity( struct mulle_slab *arena)
{
   return( arena ? _mulle_slab_get_capacity( arena) : 0);
}


static inline void
   mulle_slab_init_fixed( struct mulle_slab *arena,
                                      size_t capacity,
                                      struct mulle_allocator *allocator)
{
   if( ! arena)
      return;
   _mulle_slab_init_fixed( arena, capacity, allocator);
}


static inline void *
   mulle_slab_try_alloc( struct mulle_slab *arena,
                         size_t size,
                         unsigned int alignment)
{
   if( ! arena)
      return( NULL);
   return( _mulle_slab_try_alloc( arena, size, alignment));
}


#endif
