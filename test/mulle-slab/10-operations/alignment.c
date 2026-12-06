//
// Alignment and zero-guarantee test.
//
// Every allocation must be aligned to the requested power-of-two alignment and
// every block must be zero-initialized (the arena guarantees calloc semantics).
// We probe a spread of sizes and alignments, single- and multi-threaded.
//
#include <mulle-slab/mulle-slab.h>

#include "test-slow.h"

#include <stdalign.h>
#include <stdint.h>


#define MAX_THREADS   8
#define PER_THREAD    4000


static void
   check_zero( unsigned char *p, size_t size)
{
   size_t   i;

   for( i = 0; i < size; i++)
   {
      if( p[ i])
      {
         fprintf( stderr, "non-zero byte at offset %zu of %zu\n", i, size);
         abort();
      }
   }
}


static void
   exercise( struct mulle_slab *arena, uint64_t *rng)
{
   static const unsigned int   alignments[] = { 1, 2, 4, 8, 16, 32, 64};
   unsigned int                a;
   size_t                      size;
   unsigned char               *p;

   for( a = 0; a < sizeof( alignments) / sizeof( alignments[ 0]); a++)
   {
      size = 1 + (size_t) (test_xorshift64star( rng) % 200);

      p = _mulle_slab_calloc( arena, size, alignments[ a]);
      if( ! p)
         abort();
      if( (uintptr_t) p % alignments[ a] != 0)
      {
         fprintf( stderr, "misaligned: %p %% %u != 0 (size %zu)\n",
                  (void *) p, alignments[ a], size);
         abort();
      }
      check_zero( p, size);
      // Dirty every block so accidental reuse cannot pass a zero-only check.
      memset( p, 0xA5, size);
   }
}


static mulle_thread_rval_t
   align_thread( void *arg)
{
   struct mulle_slab   *arena = arg;
   uint64_t                        rng;
   unsigned int                    i;

   mulle_aba_register();

   rng = (uint64_t) (uintptr_t) &rng ^ 0xdeadbeefcafe1234ULL;
   if( ! rng)
      rng = 1;

   for( i = 0; i < PER_THREAD; i++)
      exercise( arena, &rng);

   mulle_aba_unregister();
   return( 0);
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   mulle_thread_t                  threads[ MAX_THREADS];
   uint64_t                        rng;
   int                             slow;
   unsigned int                    n_threads;
   unsigned int                    i;

   slow      = test_is_slow();
   n_threads = test_thread_count( 4, slow);

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, 4096, NULL);

   // single-threaded first
   rng = 0x1234567;
   for( i = 0; i < (slow ? 200 : 2000); i++)
      exercise( &arena, &rng);

   if( n_threads >= 2)
   {
      for( i = 0; i < n_threads; i++)
         if( mulle_thread_create( align_thread, &arena, &threads[ i]))
            abort();
      for( i = 0; i < n_threads; i++)
         mulle_thread_join( threads[ i]);
   }

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "OK\n");
   return( 0);
}
