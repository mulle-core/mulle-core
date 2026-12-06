//
// Consistency test: run threads that allocate concurrently, stop them, verify
// every block is intact, then rewind and repeat. Repeated N_ROUNDS times on
// the same arena, so rewind/reuse is exercised across many cycles.
//
// This mirrors mulle-concurrent's consistency test: a short burst of
// concurrency, then a single-threaded full check, repeated.
//
#include <mulle-slab/mulle-slab.h>

#include "test-slow.h"

#include <stdint.h>


#define MAX_THREADS   8
#define MAX_BLOCKS    5000
#define MAX_SIZE      128


struct slot
{
   unsigned char   *ptr;
   size_t          size;
   uint32_t        tag;
};


struct thread_info
{
   struct mulle_slab   *arena;
   unsigned int                    thread_id;
   unsigned int                    n_blocks;
   struct slot                     slots[ MAX_BLOCKS];
};


static unsigned char   pattern( uint32_t tag, size_t offset)
{
   return( (unsigned char) ((tag >> ((offset % 4) * 8)) ^ (offset * 13)));
}


static mulle_thread_rval_t
   worker( void *arg)
{
   struct thread_info   *info = arg;
   uint64_t             rng;
   unsigned int         i;
   size_t               size;
   size_t               j;
   unsigned char        *p;

   mulle_aba_register();

   rng = (uint64_t) (uintptr_t) &rng ^ 0x2545F4914F6CDD1DULL;
   if( ! rng)
      rng = 1;

   for( i = 0; i < info->n_blocks; i++)
   {
      size = 1 + (size_t) (test_xorshift64star( &rng) % MAX_SIZE);
      p    = _mulle_slab_alloc( info->arena, size, 1);
      if( ! p)
         abort();

      info->slots[ i].ptr  = p;
      info->slots[ i].size = size;
      info->slots[ i].tag  = (uint32_t) (info->thread_id * MAX_BLOCKS + i + 1);
      for( j = 0; j < size; j++)
      {
         if( p[ j])
         {
            fprintf( stderr, "reuse handed out nonzero memory\n");
            abort();
         }
         p[ j] = pattern( info->slots[ i].tag, j);
      }
   }

   mulle_aba_unregister();
   return( 0);
}


static void
   check_all( struct thread_info *infos, unsigned int n_threads, unsigned int n_blocks)
{
   unsigned int   i;
   unsigned int   j;
   size_t         k;

   for( i = 0; i < n_threads; i++)
   {
      for( j = 0; j < n_blocks; j++)
      {
         unsigned char   *p    = infos[ i].slots[ j].ptr;
         size_t          size  = infos[ i].slots[ j].size;
         uint32_t        tag   = infos[ i].slots[ j].tag;

         for( k = 0; k < size; k++)
         {
            if( p[ k] != pattern( tag, k))
            {
               fprintf( stderr, "round inconsistency: thread %u block %u byte %zu\n",
                        i, j, k);
               abort();
            }
         }
      }
   }
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   struct thread_info              *infos;
   mulle_thread_t                  threads[ MAX_THREADS];
   unsigned int                    n_threads;
   unsigned int                    n_blocks;
   unsigned int                    n_rounds;
   unsigned int                    round;
   unsigned int                    i;
   int                             slow;

   slow      = test_is_slow();
   n_threads = test_thread_count( 4, slow);
   n_rounds  = slow ? 5 : 50;
   n_blocks  = slow ? 300 : 2000;

   infos = calloc( n_threads, sizeof( struct thread_info));
   if( ! infos)
      abort();

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, 4096, NULL);

   for( round = 0; round < n_rounds; round++)
   {
      for( i = 0; i < n_threads; i++)
      {
         infos[ i].arena     = &arena;
         infos[ i].thread_id = i;
         infos[ i].n_blocks  = n_blocks;
         if( mulle_thread_create( worker, &infos[ i], &threads[ i]))
            abort();
      }
      for( i = 0; i < n_threads; i++)
         mulle_thread_join( threads[ i]);

      // single-threaded full check
      check_all( infos, n_threads, n_blocks);

      // reclaim for the next round
      if( round + 1 < n_rounds)
      {
         switch( round % 4)
         {
         case 0:
            _mulle_slab_rewind( &arena);
            break;
         case 1:
            _mulle_slab_reset_keep_percentage( &arena, 50);
            break;
         case 2:
            _mulle_slab_reset_keep_pages( &arena, 1);
            break;
         default:
            _mulle_slab_reset( &arena);
            break;
         }
      }
   }

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   free( infos);

   printf( "OK\n");
   return( 0);
}
