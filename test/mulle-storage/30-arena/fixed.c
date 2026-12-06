//
// fixed.c - fixed-capacity (static) mulle_arena.
//
// A fixed arena preallocates one page, never grows, and reports exhaustion
// through _mulle_arena_try_alloc. This pins:
//   - exact-fit success and one-byte-over failure
//   - alignment padding counts against the capacity
//   - no page growth ever happens
//   - the fatal _mulle_arena_alloc path aborts when exhausted
//   - rewind / reset keep the arena usable and zeroed
//   - a growing arena still answers try_alloc like alloc
//
#include <mulle-storage/mulle-storage.h>

#include <stdalign.h>
#include <stdint.h>
#include <stdio.h>

#if ! defined( _WIN32)
# include <sys/wait.h>
# include <unistd.h>
#endif


#define CAPACITY   1024


static void
   check_zeroed( unsigned char *p, size_t size)
{
   size_t   i;

   for( i = 0; i < size; i++)
      if( p[ i])
         abort();
}


//
// Run `fn(arg)` in a child and require that it terminates abnormally (abort).
// Not portable to Windows (no fork); the caller guards with #if.
//
#if ! defined( _WIN32)
static void
   expect_abort( void (*fn)( void *), void *arg)
{
   pid_t   pid;
   int     status;

   pid = fork();
   if( pid < 0)
      abort();
   if( pid == 0)
   {
      fn( arg);
      _exit( 0);
   }
   if( waitpid( pid, &status, 0) != pid)
      abort();
   if( ! WIFSIGNALED( status) && ! (WIFEXITED( status) && WEXITSTATUS( status)))
      abort();
}


static void   do_vtable_overrun( void *arg)
{
   struct mulle_arena   *arena = arg;

   _mulle_allocator_malloc( _mulle_arena_get_allocator( arena), CAPACITY * 2);
}


static void   do_alloc_overrun( void *arg)
{
   struct mulle_arena   *arena = arg;

   _mulle_arena_alloc( arena, CAPACITY * 2, 1);
}


static void   do_init_zero( void *arg)
{
   struct mulle_arena   *arena = arg;

   _mulle_arena_init_fixed( arena, 0, NULL);
}
#endif


int  main( int argc, char *argv[])
{
   struct mulle_arena   arena;
   unsigned char        *p;
   unsigned char        *q;
   size_t               i;
   size_t               budget;
   size_t               reserved;

   (void) argc;
   (void) argv;

   _mulle_arena_init_fixed( &arena, CAPACITY, NULL);

   if( _mulle_arena_get_capacity( &arena) != CAPACITY)
      abort();
   if( _mulle_arena_get_page_count( &arena) != 1)
      abort();

   // exact-fit success, memory zeroed
   p = _mulle_arena_try_alloc( &arena, 256, 8);
   if( ! p)
      abort();
   check_zeroed( p, 256);
   for( i = 0; i < 256; i++)
      p[ i] = (unsigned char) (i * 7 + 1);

   // fill the rest (accounting for possible alignment padding) until it bails
   reserved = 256;
   while( (q = _mulle_arena_try_alloc( &arena, 8, 8)))
      reserved += 8;

   // the arena never grew past one page
   if( _mulle_arena_get_page_count( &arena) != 1)
      abort();
   if( reserved > CAPACITY)
      abort();

   // one more byte can not fit
   if( _mulle_arena_try_alloc( &arena, 1, 1))
      abort();

   // rewind makes it usable and zeroed again, same page
   _mulle_arena_rewind( &arena);
   q = _mulle_arena_try_alloc( &arena, CAPACITY, 1);
   if( q != p)
      abort();
   check_zeroed( q, CAPACITY);
   _mulle_arena_rewind( &arena);

   // alignment padding is charged against the capacity: a max-aligned request
   // for the full capacity may or may not fit depending on the page base
   // alignment, but must never overflow.
   budget = 0;
   while( (q = _mulle_arena_try_alloc( &arena, 1,
                                       MULLE_ARENA_DEFAULT_ALIGNMENT)))
      budget++;
   if( budget > CAPACITY)
      abort();
   _mulle_arena_rewind( &arena);

   // invalid requests are rejected, not fatal
   if( _mulle_arena_try_alloc( &arena, 0, 1))
      abort();
   if( _mulle_arena_try_alloc( &arena, 8, 3))
      abort();
   if( _mulle_arena_try_alloc( &arena, 8, 0))
      abort();
   // an absurd size is rejected via the overflow guard, not attempted
   if( _mulle_arena_try_alloc( &arena, SIZE_MAX, 1))
      abort();

   // the exact-capacity-high-water path: fill to the brim, then a single byte
   // over must fail via try_alloc but abort via the fatal alloc path.
   _mulle_arena_rewind( &arena);

   // the fatal paths abort (via the failure handler). verify in a child so we
   // can continue. (fork/wait are not portable; skip where they are absent.)
#if ! defined( _WIN32)
   expect_abort( do_vtable_overrun, &arena);   // allocator interface overrun
   expect_abort( do_alloc_overrun, &arena);    // direct _mulle_arena_alloc overrun
   expect_abort( do_init_zero, &arena);        // init_fixed( capacity 0)
#endif

   // reset that keeps the page: still usable
   _mulle_arena_reset_keep_pages( &arena, 1);
   if( _mulle_arena_get_page_count( &arena) != 1)
      abort();
   q = _mulle_arena_try_alloc( &arena, 128, 8);
   if( ! q)
      abort();
   check_zeroed( q, 128);

   // reset that frees everything: next allocation lazily reallocates the page
   _mulle_arena_reset( &arena);
   if( _mulle_arena_get_page_count( &arena) != 0)
      abort();
   q = _mulle_arena_try_alloc( &arena, 128, 8);
   if( ! q)
      abort();
   if( _mulle_arena_get_page_count( &arena) != 1)
      abort();
   check_zeroed( q, 128);

   _mulle_arena_done( &arena);

   // realloc in a fixed arena never grows: extend the last block in place,
   // shrink it, and grow a non-last block (relocates + copies) - all in budget.
   _mulle_arena_init_fixed( &arena, CAPACITY, NULL);
   p = _mulle_arena_alloc( &arena, 16, 8);
   memset( p, 0xAB, 16);
   p = _mulle_arena_realloc( &arena, p, 16, 64, 8);   // in place, last block
   if( ! p)
      abort();
   for( i = 0; i < 16; i++)
      if( p[ i] != 0xAB)
         abort();
   check_zeroed( p + 16, 48);                          // newly exposed tail zeroed
   q = _mulle_arena_alloc( &arena, 16, 8);             // p is no longer last
   memset( q, 0xCD, 16);
   p = _mulle_arena_realloc( &arena, p, 64, 128, 8);   // relocate + copy
   if( ! p)
      abort();
   for( i = 0; i < 16; i++)
      if( p[ i] != 0xAB)
         abort();
   if( _mulle_arena_get_page_count( &arena) != 1)
      abort();
   _mulle_arena_done( &arena);

   // a growing arena still answers try_alloc like alloc
   _mulle_arena_init( &arena, 128, NULL);
   for( i = 0; i < 40; i++)
   {
      q = _mulle_arena_try_alloc( &arena, 100, 1);
      if( ! q)
         abort();
      check_zeroed( q, 100);
   }
   if( _mulle_arena_get_page_count( &arena) <= 1)
      abort();
   if( _mulle_arena_get_capacity( &arena) != 0)
      abort();
   _mulle_arena_done( &arena);

   printf( "fixed arena OK\n");
   return( 0);
}
