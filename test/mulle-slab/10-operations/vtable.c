//
// mulle_allocator vtable test: calloc / reallocarray / free through the
// allocator interface, checking zero-init and data preservation on grow and
// shrink. reallocarray always moves in the concurrent arena (no in-place
// growth), so this also exercises the size-header bookkeeping.
//
#include <mulle-slab/mulle-slab.h>

#include <stdalign.h>
#include <stdint.h>

#include "test-slow.h"


static mulle_thread_rval_t   resize_worker( void *arg)
{
   struct mulle_allocator   *allocator = arg;
   unsigned int             i;
   unsigned int             j;
   unsigned char            *old;
   unsigned char            *p;
   unsigned char            *shrunk;

   mulle_aba_register();
   for( i = 0; i < 128; i++)
   {
      old = _mulle_allocator_calloc( allocator, 13, 1);
      for( j = 0; j < 13; j++)
         if( old[ j])
            abort();
      memset( old, 0xAB, 13);
      p = _mulle_allocator_reallocarray( allocator, old, 257, 1);
      for( j = 0; j < 257; j++)
         if( p[ j] != (j < 13 ? 0xAB : 0))
            abort();
      memset( p, 0xCD, 257);
      shrunk = _mulle_allocator_reallocarray( allocator, p, 7, 1);
      for( j = 0; j < 7; j++)
         if( shrunk[ j] != 0xCD)
            abort();
      // The abandoned allocations remain live until the arena is reset.
      for( j = 0; j < 13; j++)
         if( old[ j] != 0xAB)
            abort();
      _mulle_allocator_free( allocator, shrunk);
   }
   mulle_aba_unregister();
   return( 0);
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   struct mulle_allocator          *allocator;
   int                             *a;
   int                             *b;
   unsigned int                    i;
   unsigned int                    n_threads;
   mulle_thread_t                  threads[ 4];

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, 512, NULL);
   allocator = _mulle_slab_as_allocator( &arena);

   // malloc is aligned like max_align_t
   {
      void   *p = _mulle_allocator_malloc( allocator, 37);
      if( ! p)
         abort();
      if( (uintptr_t) p % MULLE_SLAB_DEFAULT_ALIGNMENT != 0)
         abort();
      _mulle_allocator_free( allocator, p);
   }

   // calloc zeroes
   a = _mulle_allocator_calloc( allocator, 16, sizeof( int));
   for( i = 0; i < 16; i++)
      if( a[ i])
         abort();

   // Grow: preserve the old prefix and never read beyond the old allocation.
   for( i = 0; i < 16; i++)
      a[ i] = (int) i + 1;
   b = _mulle_allocator_reallocarray( allocator, a, 64, sizeof( int));
   if( ! b)
      abort();
   for( i = 0; i < 16; i++)
      if( b[ i] != (int) i + 1)
         abort();
   for( i = 16; i < 64; i++)
      if( b[ i])
         abort();

   // shrink: leading contents preserved
   a = _mulle_allocator_reallocarray( allocator, b, 8, sizeof( int));
   for( i = 0; i < 8; i++)
      if( a[ i] != (int) i + 1)
         abort();

   // free is a no-op and must not crash; memory reclaimed on done
   _mulle_allocator_free( allocator, a);

   // allocate many blocks through the vtable to exercise size headers + growth
   for( i = 0; i < 2000; i++)
   {
      size_t   n = 1 + (i % 40);
      int      *p;
      size_t   j;

      p = _mulle_allocator_calloc( allocator, n, sizeof( int));
      for( j = 0; j < n; j++)
         if( p[ j])
            abort();
      p[ 0] = (int) i;
   }

   n_threads = test_thread_count( 4, test_is_slow());
   for( i = 0; i < n_threads; i++)
      if( mulle_thread_create( resize_worker, allocator, &threads[ i]))
         abort();
   for( i = 0; i < n_threads; i++)
      mulle_thread_join( threads[ i]);

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "OK\n");
   return( 0);
}
