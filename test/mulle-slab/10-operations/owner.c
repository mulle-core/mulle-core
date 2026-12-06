//
// Owner-based correctness test.
//
// Every thread allocates its own blocks and stamps each with a pattern unique
// to that block. After joining, every block is checked byte-for-byte. If the
// bump pointer ever handed the same memory to two allocations, one block would
// have clobbered another and the check fails. This is the ground-truth test
// for the lock-free CAS fast path and page growth.
//
// Vary sizes, alignments and direct/vtable calls, forcing frequent growth.
// Sort all returned intervals to catch overlaps within the same owner as well.
//
#include <mulle-slab/mulle-slab.h>

#include "test-slow.h"

#include <stdint.h>


#define MAX_THREADS   16
#define MAX_BLOCKS    20000
#define MAX_SIZE      300


struct block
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
   struct block                    blocks[ MAX_BLOCKS];
};


static unsigned char   pattern( uint32_t tag, size_t offset)
{
   return( (unsigned char) ((tag >> ((offset % 4) * 8)) ^ (offset * 13)));
}


static int   compare_blocks( void const *a, void const *b)
{
   uintptr_t   x;
   uintptr_t   y;

   x = (uintptr_t) ((struct block const *) a)->ptr;
   y = (uintptr_t) ((struct block const *) b)->ptr;
   return( (x > y) - (x < y));
}


static mulle_thread_rval_t
   owner_thread( void *arg)
{
   struct thread_info   *info = arg;
   uint64_t             rng;
   unsigned int         i;
   unsigned char        *p;
   size_t               size;
   size_t               j;
   unsigned int         alignment;

   mulle_aba_register();

   rng = (uint64_t) (uintptr_t) &rng ^ 0x9e3779b97f4a7c15ULL;
   if( ! rng)
      rng = 1;

   for( i = 0; i < info->n_blocks; i++)
   {
      size = 1 + (size_t) (test_xorshift64star( &rng) % MAX_SIZE);
      alignment = 1U << (i % 8);
      switch( i % 4)
      {
      case 0:
         p = _mulle_slab_alloc( info->arena, size, alignment);
         break;
      case 1:
         p = _mulle_slab_calloc( info->arena, size, alignment);
         break;
      case 2:
         p = _mulle_allocator_calloc( (struct mulle_allocator *) info->arena, size, 1);
         alignment = MULLE_SLAB_DEFAULT_ALIGNMENT;
         break;
      default:
         p = _mulle_allocator_malloc( (struct mulle_allocator *) info->arena, size);
         alignment = MULLE_SLAB_DEFAULT_ALIGNMENT;
         break;
      }
      if( ! p)
         abort();
      if( (uintptr_t) p % alignment)
         abort();

      info->blocks[ i].ptr  = p;
      info->blocks[ i].size = size;
      info->blocks[ i].tag  = (uint32_t) (info->thread_id * MAX_BLOCKS + i + 1);

      for( j = 0; j < size; j++)
      {
         if( p[ j])
            abort();
         p[ j] = pattern( info->blocks[ i].tag, j);
      }
   }

   mulle_aba_unregister();
   return( 0);
}


static void
   run_round( unsigned int n_threads, unsigned int n_blocks)
{
   struct mulle_slab   arena;
   mulle_thread_t                  threads[ MAX_THREADS];
   struct thread_info              *infos;
   unsigned int                    i;
   unsigned int                    j;
   unsigned int                    k;
   size_t                          total_allocated;
   struct block                    *sorted;
   size_t                          count;

   infos = calloc( n_threads, sizeof( struct thread_info));
   if( ! infos)
      abort();

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, 4096, NULL);

   for( i = 0; i < n_threads; i++)
   {
      infos[ i].arena     = &arena;
      infos[ i].thread_id = i;
      infos[ i].n_blocks  = n_blocks;
      if( mulle_thread_create( owner_thread, &infos[ i], &threads[ i]))
         abort();
   }
   for( i = 0; i < n_threads; i++)
      mulle_thread_join( threads[ i]);

   // verify every block is intact (no overlaps)
   total_allocated = 0;
   for( i = 0; i < n_threads; i++)
   {
      for( j = 0; j < n_blocks; j++)
      {
         unsigned char   *p = infos[ i].blocks[ j].ptr;
         size_t          size = infos[ i].blocks[ j].size;
         uint32_t        tag = infos[ i].blocks[ j].tag;

         total_allocated += size;
         for( k = 0; k < size; k++)
         {
            if( p[ k] != pattern( tag, k))
            {
               fprintf( stderr,
                        "overlap/corruption: thread %u block %u byte %u\n",
                        i, j, k);
               abort();
            }
         }
      }
   }

   count  = (size_t) n_threads * n_blocks;
   sorted = malloc( count * sizeof( *sorted));
   if( ! sorted)
      abort();
   for( i = 0; i < n_threads; i++)
      memcpy( &sorted[ (size_t) i * n_blocks], infos[ i].blocks,
              n_blocks * sizeof( *sorted));
   qsort( sorted, count, sizeof( *sorted), compare_blocks);
   for( i = 1; i < count; i++)
      if( (uintptr_t) sorted[ i - 1].ptr + sorted[ i - 1].size >
          (uintptr_t) sorted[ i].ptr)
      {
         fprintf( stderr, "returned allocation intervals overlap\n");
         abort();
      }
   free( sorted);

   // sanity: we must have grown past a single page
   if( total_allocated > 4096 &&
       _mulle_slab_get_page_count( &arena) < 2)
   {
      fprintf( stderr, "expected multiple pages for %zu bytes\n", total_allocated);
      abort();
   }

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   free( infos);
}


int   main( int argc, char *argv[])
{
   int            slow;
   unsigned int   n_threads;

   slow      = test_is_slow();
   n_threads = test_thread_count( 8, slow);

   // single-threaded first (deterministic), then increasing concurrency
   run_round( 1, slow ? 2000 : MAX_BLOCKS);

   if( n_threads >= 2)
      run_round( 2, slow ? 1000 : 8000);
   if( ! slow && n_threads >= 4)
      run_round( 4, 6000);
   if( ! slow && n_threads >= 8)
      run_round( 8, 4000);

   printf( "OK\n");
   return( 0);
}
