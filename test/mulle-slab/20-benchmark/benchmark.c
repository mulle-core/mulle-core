#include <mulle-slab/mulle-slab.h>
#include <mulle-storage/mulle-storage.h>

#include <stdio.h>
#include <stdlib.h>
#include <stdalign.h>
#include <time.h>


#define N_THREADS     4
#define N_ALLOCS      1000000
#define ALLOC_SIZE    64


// --- mutex-wrapped arena ---

struct mutex_arena
{
   struct mulle_arena       arena;
   mulle_thread_mutex_t    lock;
};


static void
   mutex_arena_init( struct mutex_arena *ma, size_t page_size)
{
   _mulle_arena_init( &ma->arena, page_size, NULL);
   mulle_thread_mutex_init( &ma->lock);
}


static void
   mutex_arena_done( struct mutex_arena *ma)
{
   _mulle_arena_done( &ma->arena);
   mulle_thread_mutex_done( &ma->lock);
}


static void *
   mutex_arena_alloc( struct mutex_arena *ma, size_t size, unsigned int alignment)
{
   void   *p;

   mulle_thread_mutex_lock( &ma->lock);
   p = _mulle_arena_alloc( &ma->arena, size, alignment);
   mulle_thread_mutex_unlock( &ma->lock);
   return( p);
}


// --- timing helpers ---

static inline uint64_t
   now_ns( void)
{
   struct timespec   ts;

   clock_gettime( CLOCK_MONOTONIC, &ts);
   return( (uint64_t) ts.tv_sec * 1000000000ULL + (uint64_t) ts.tv_nsec);
}


// --- thread arguments ---

struct mutex_thread_info
{
   struct mutex_arena   *arena;
   uint64_t             total_ns;
   uint64_t             wait_ns;    // time spent waiting on lock
};


struct concurrent_thread_info
{
   struct mulle_slab   *arena;
   uint64_t                        total_ns;
};


// --- mutex arena thread ---

static mulle_thread_rval_t
   mutex_thread( void *arg)
{
   struct mutex_thread_info   *info = arg;
   unsigned int               i;
   uint64_t                   t0;
   uint64_t                   t1;
   uint64_t                   start;
   uint64_t                   wait_total = 0;

   start = now_ns();
   for( i = 0; i < N_ALLOCS; i++)
   {
      t0 = now_ns();
      mulle_thread_mutex_lock( &info->arena->lock);
      t1 = now_ns();
      wait_total += (t1 - t0);
      _mulle_arena_alloc( &info->arena->arena, ALLOC_SIZE, alignof( max_align_t));
      mulle_thread_mutex_unlock( &info->arena->lock);
   }
   info->total_ns = now_ns() - start;
   info->wait_ns  = wait_total;
   return( 0);
}


// --- concurrent arena thread ---

static mulle_thread_rval_t
   concurrent_thread( void *arg)
{
   struct concurrent_thread_info   *info = arg;
   unsigned int                    i;
   uint64_t                        start;

   mulle_aba_register();

   start = now_ns();
   for( i = 0; i < N_ALLOCS; i++)
   {
      _mulle_slab_alloc( info->arena, ALLOC_SIZE, alignof( max_align_t));
   }
   info->total_ns = now_ns() - start;

   mulle_aba_unregister();
   return( 0);
}


int  main( int argc, char *argv[])
{
   struct mutex_arena              ma;
   struct mulle_slab   ca;
   mulle_thread_t                  threads[ N_THREADS];
   struct mutex_thread_info        minfos[ N_THREADS ];
   struct concurrent_thread_info   cinfos[ N_THREADS ];
   unsigned int                    i;
   uint64_t                        t0;
   uint64_t                        t1;
   uint64_t                        total_wait;
   uint64_t                        total_time;

   printf( "Benchmark: %d threads x %d allocs of %d bytes\n\n",
           N_THREADS, N_ALLOCS, ALLOC_SIZE);

   // --- mutex arena benchmark ---
   mutex_arena_init( &ma, 65536);

   t0 = now_ns();
   for( i = 0; i < N_THREADS; i++)
   {
      minfos[ i].arena = &ma;
      minfos[ i].total_ns = 0;
      minfos[ i].wait_ns  = 0;
      if( mulle_thread_create( mutex_thread, &minfos[ i], &threads[ i]))
         abort();
   }
   for( i = 0; i < N_THREADS; i++)
      mulle_thread_join( threads[ i]);
   t1 = now_ns();

   printf( "mutex-arena (wall): %8.2f ms\n", (double)(t1 - t0) / 1e6);
   total_wait = 0;
   total_time = 0;
   for( i = 0; i < N_THREADS; i++)
   {
      total_wait += minfos[ i].wait_ns;
      total_time += minfos[ i].total_ns;
   }
   printf( "  avg thread time:  %8.2f ms\n", (double) total_time / N_THREADS / 1e6);
   printf( "  avg lock wait:    %8.2f ms  (%.1f%% of thread time)\n",
           (double) total_wait / N_THREADS / 1e6,
           100.0 * (double) total_wait / (double) total_time);
   printf( "  per-alloc:        %8.1f ns\n",
           (double)(t1 - t0) / (N_THREADS * (double) N_ALLOCS));

   mutex_arena_done( &ma);

   // --- concurrent arena benchmark ---
   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &ca, 65536, NULL);

   t0 = now_ns();
   for( i = 0; i < N_THREADS; i++)
   {
      cinfos[ i].arena = &ca;
      cinfos[ i].total_ns = 0;
      if( mulle_thread_create( concurrent_thread, &cinfos[ i], &threads[ i]))
         abort();
   }
   for( i = 0; i < N_THREADS; i++)
      mulle_thread_join( threads[ i]);
   t1 = now_ns();

   printf( "\nmulle-slab (wall): %8.2f ms\n", (double)(t1 - t0) / 1e6);
   total_time = 0;
   for( i = 0; i < N_THREADS; i++)
      total_time += cinfos[ i].total_ns;
   printf( "  avg thread time:  %8.2f ms\n", (double) total_time / N_THREADS / 1e6);
   printf( "  per-alloc:        %8.1f ns\n",
           (double)(t1 - t0) / (N_THREADS * (double) N_ALLOCS));

   _mulle_slab_done( &ca);

   mulle_aba_unregister();
   mulle_aba_done();

   // --- single-threaded baseline (plain arena, no lock) ---
   {
      struct mulle_arena   plain;
      uint64_t             st0, st1;

      _mulle_arena_init( &plain, 65536, NULL);
      st0 = now_ns();
      for( i = 0; i < N_ALLOCS; i++)
         _mulle_arena_alloc( &plain, ALLOC_SIZE, alignof( max_align_t));
      st1 = now_ns();
      printf( "\nsingle-thread arena (baseline): %.2f ms  (%.1f ns/alloc)\n",
              (double)(st1 - st0) / 1e6,
              (double)(st1 - st0) / N_ALLOCS);
      _mulle_arena_done( &plain);
   }

   return( 0);
}
