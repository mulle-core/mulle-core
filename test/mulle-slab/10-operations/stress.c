//
// stress.c - sustained concurrent hammering of the arena.
//
// Unlike consistency.c (a few rounds of burst + verify), this runs many
// rounds across the full CPU count, mixes alignments and sizes, and exercises
// both a growing arena (with every reset variant) and a fixed-capacity arena.
// Content is verified after each round so any lost/overlapping reservation is
// caught. Under valgrind the load is scaled down via test-slow.h.
//
#include <mulle-slab/mulle-slab.h>

#include "test-slow.h"

#include <stdint.h>


#define MAX_THREADS    16
#define MAX_BLOCKS     4000
#define MAX_SIZE       256
#define MAX_ALIGN      64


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
   int                             fixed;
   struct slot                     slots[ MAX_BLOCKS];
};


static unsigned char   pattern( uint32_t tag, size_t offset)
{
   return( (unsigned char) ((tag >> ((offset % 4) * 8)) ^ (offset * 17)));
}


static unsigned int   next_pow2( unsigned int v)
{
   unsigned int   p = 1;

   while( p < v)
      p <<= 1;
   return( p);
}


static mulle_thread_rval_t
   worker( void *arg)
{
   struct thread_info   *info = arg;
   uint64_t             rng;
   unsigned int         i;
   size_t               size;
   unsigned int         align;
   size_t               j;
   unsigned char        *p;

   mulle_aba_register();

   rng = (uint64_t) (uintptr_t) &rng ^ 0x9E3779B97F4A7C15ULL;
   if( ! rng)
      rng = 1;

   for( i = 0; i < info->n_blocks; i++)
   {
      size  = 1 + (size_t) (test_xorshift64star( &rng) % MAX_SIZE);
      align = next_pow2( 1 + (unsigned int) (test_xorshift64star( &rng) % MAX_ALIGN));

      p = _mulle_slab_try_alloc( info->arena, size, align);
      if( ! p)
      {
         if( ! info->fixed)
         {
            fprintf( stderr, "growing arena ran out of memory\n");
            abort();
         }
         // fixed arena may legitimately exhaust; stop early.
         info->n_blocks = i;
         break;
      }
      if( (uintptr_t) p % align != 0)
      {
         fprintf( stderr, "misaligned block %p for alignment %u\n", p, align);
         abort();
      }

      info->slots[ i].ptr  = p;
      info->slots[ i].size = size;
      info->slots[ i].tag  = (uint32_t) (info->thread_id * MAX_BLOCKS + i + 1);
      for( j = 0; j < size; j++)
      {
         if( p[ j])
         {
            fprintf( stderr, "alloc handed out nonzero memory\n");
            abort();
         }
         p[ j] = pattern( info->slots[ i].tag, j);
      }
   }

   mulle_aba_unregister();
   return( 0);
}


static void
   check_all( struct thread_info *infos, unsigned int n_threads)
{
   unsigned int   i;
   unsigned int   j;
   size_t         k;

   for( i = 0; i < n_threads; i++)
      for( j = 0; j < infos[ i].n_blocks; j++)
      {
         unsigned char   *p    = infos[ i].slots[ j].ptr;
         size_t          size  = infos[ i].slots[ j].size;
         uint32_t        tag   = infos[ i].slots[ j].tag;

         for( k = 0; k < size; k++)
            if( p[ k] != pattern( tag, k))
            {
               fprintf( stderr, "round inconsistency: thread %u block %u byte %zu\n",
                        i, j, k);
               abort();
            }
      }
}


static void
   run_round( struct mulle_slab *arena,
              struct thread_info *infos,
              unsigned int n_threads,
              unsigned int n_blocks,
              int fixed)
{
   mulle_thread_t   threads[ MAX_THREADS];
   unsigned int     i;

   for( i = 0; i < n_threads; i++)
   {
      infos[ i].arena     = arena;
      infos[ i].thread_id = i;
      infos[ i].n_blocks  = n_blocks;
      infos[ i].fixed     = fixed;
      if( mulle_thread_create( worker, &infos[ i], &threads[ i]))
         abort();
   }
   for( i = 0; i < n_threads; i++)
      mulle_thread_join( threads[ i]);

   check_all( infos, n_threads);
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   struct thread_info              *infos;
   unsigned int                    n_threads;
   unsigned int                    n_blocks;
   unsigned int                    n_rounds;
   unsigned int                    round;
   int                             slow;

   slow      = test_is_slow();
   n_threads = test_thread_count( 8, slow);
   n_rounds  = slow ? 8 : 200;
   n_blocks  = slow ? 200 : 1500;

   infos = calloc( n_threads, sizeof( struct thread_info));
   if( ! infos)
      abort();

   mulle_aba_init( NULL);
   mulle_aba_register();

   // --- growing arena: hammer growth and every reset variant --------------
   _mulle_slab_init( &arena, 4096, NULL);

   for( round = 0; round < n_rounds; round++)
   {
      run_round( &arena, infos, n_threads, n_blocks, 0);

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

   // --- fixed arena: contention on a single CAS-reserved page -------------
   // Size the budget so a round almost fills it, forcing exhaustion races.
   _mulle_slab_init_fixed( &arena,
                                       (size_t) n_threads * n_blocks * 32,
                                       NULL);
   for( round = 0; round < (slow ? 4 : 40); round++)
   {
      run_round( &arena, infos, n_threads, n_blocks, 1);
      _mulle_slab_rewind( &arena);
   }
   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   free( infos);

   printf( "OK\n");
   return( 0);
}
