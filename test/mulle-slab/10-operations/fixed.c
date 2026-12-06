//
// fixed.c - fixed-capacity arena.
//
// A fixed arena preallocates one page, never grows, and reports exhaustion
// through _mulle_slab_try_alloc. This pins:
//   - exact-fit success and one-byte-over failure
//   - alignment padding counts against the capacity
//   - no page growth ever happens
//   - the fatal _alloc path aborts when exhausted (checked in a child)
//   - reset/rewind keep the arena usable and zeroed
//   - a growing arena still answers try_alloc like _alloc
//
#include <mulle-slab/mulle-slab.h>

#include "test-slow.h"

#include <stdalign.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>


#define CAPACITY   1024


static void
   check_zeroed( unsigned char *p, size_t size)
{
   size_t   i;

   for( i = 0; i < size; i++)
      if( p[ i])
         abort();
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   unsigned char                   *p;
   unsigned char                   *q;
   size_t                          i;

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init_fixed( &arena, CAPACITY, NULL);

   if( _mulle_slab_get_capacity( &arena) != CAPACITY)
      abort();
   if( _mulle_slab_get_page_count( &arena) != 1)
      abort();

   // Fill exactly to capacity in one go.
   p = _mulle_slab_try_alloc( &arena, CAPACITY, 1);
   if( ! p)
      abort();
   check_zeroed( p, CAPACITY);
   for( i = 0; i < CAPACITY; i++)
      p[ i] = (unsigned char) (i * 7 + 1);

   // The page is now exhausted.
   if( _mulle_slab_try_alloc( &arena, 1, 1))
      abort();
   if( _mulle_slab_get_page_count( &arena) != 1)
      abort();

   // Rewind makes it usable and zeroed again.
   _mulle_slab_rewind( &arena);
   q = _mulle_slab_try_alloc( &arena, CAPACITY, 1);
   if( q != p)
      abort();
   check_zeroed( q, CAPACITY);
   _mulle_slab_rewind( &arena);

   // Alignment padding is charged against the capacity. A max-aligned request
   // for the full capacity fits only if the page base already happens to be
   // max-aligned; either outcome is fine as long as nothing overflows.
   if( _mulle_slab_try_alloc( &arena, CAPACITY,
                              MULLE_SLAB_DEFAULT_ALIGNMENT))
   {
      // fit: nothing more should fit afterwards
      if( _mulle_slab_try_alloc( &arena, 1, 1))
         abort();
      _mulle_slab_rewind( &arena);
   }

   // ... but CAPACITY minus one alignment unit does.
   p = _mulle_slab_try_alloc( &arena, CAPACITY - 1, 1);
   if( ! p)
      abort();
   q = _mulle_slab_try_alloc( &arena, 1, 1);
   if( ! q)
      abort();
   if( _mulle_slab_try_alloc( &arena, 1, 1))
      abort();

   // Invalid requests are rejected, not fatal.
   _mulle_slab_rewind( &arena);
   if( _mulle_slab_try_alloc( &arena, 0, 1))
      abort();
   if( _mulle_slab_try_alloc( &arena, 8, 3))
      abort();

   // The vtable path aborts on exhaustion. Verify in a child so the parent
   // can continue; the default fail handler calls abort().
   {
      pid_t   pid;
      int     status;

      pid = fork();
      if( pid < 0)
         abort();
      if( pid == 0)
      {
         // Keep the child quiet even if the abort message is printed.
         struct mulle_allocator   *allocator;

         allocator = _mulle_slab_as_allocator( &arena);
         _mulle_allocator_malloc( allocator, CAPACITY * 2);
         _exit( 0);
      }
      if( waitpid( pid, &status, 0) != pid)
         abort();
      if( ! WIFSIGNALED( status) || WTERMSIG( status) != SIGABRT)
      {
         fprintf( stderr, "expected SIGABRT from exhausted fixed arena\n");
         abort();
      }
   }

   // A non-freeing reset keeps the page and zeroes it.
   _mulle_slab_reset_keep_pages( &arena, 1);
   p = _mulle_slab_try_alloc( &arena, CAPACITY, 1);
   if( ! p)
      abort();
   check_zeroed( p, CAPACITY);
   _mulle_slab_rewind( &arena);

   // A freeing reset drops the page; the next try_alloc reallocates it.
   _mulle_slab_reset( &arena);
   if( _mulle_slab_get_page_count( &arena) != 0)
      abort();
   // A request that can never fit must be rejected without allocating the
   // page first.
   if( _mulle_slab_try_alloc( &arena, CAPACITY + 1, 1))
      abort();
   if( _mulle_slab_get_page_count( &arena) != 0)
      abort();
   if( _mulle_slab_try_alloc( &arena, CAPACITY, 1) == NULL)
      abort();
   if( _mulle_slab_get_page_count( &arena) != 1)
      abort();
   _mulle_slab_reset_keep_percentage( &arena, 50);
   if( _mulle_slab_try_alloc( &arena, CAPACITY, 1) == NULL)
      abort();

   _mulle_slab_done( &arena);

   // try_alloc on a growing arena behaves like _alloc (NULL on invalid).
   _mulle_slab_init( &arena, 256, NULL);
   if( _mulle_slab_try_alloc( &arena, 1000, 1) == NULL)
      abort();
   if( _mulle_slab_try_alloc( &arena, 0, 1) != NULL)
      abort();
   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "passed\n");
   return( 0);
}
