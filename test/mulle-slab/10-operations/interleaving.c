// Deterministic scheduling, following mulle-concurrent's migration_stall.c.
// Park allocators at each reservation/publication stage, let another thread
// make progress, then resume and check bounds, disjointness and contents.
// These scenarios also work on one CPU; no timing assumptions or sleeps.
#include <mulle-thread/mulle-thread.h>

static void   test_race_point( int site);
#define mulle_slab_race_point( site)   test_race_point( site)
#include <mulle-slab/mulle-slab.h>

#include <stdio.h>
#include <stdlib.h>


static mulle_thread_tss_t       role_key;
static mulle_atomic_pointer_t   parked[ 3];
static mulle_atomic_pointer_t   released[ 3];
static mulle_atomic_pointer_t   sites[ 3];


struct job
{
   struct mulle_slab   *arena;
   mulle_thread_t                  thread;
   unsigned char                   *p;
   size_t                          size;
   unsigned int                    alignment;
   int                             role;
   unsigned char                   tag;
};


static void   require( int condition, char *message)
{
   if( ! condition)
   {
      fprintf( stderr, "%s\n", message);
      abort();
   }
}


static void   test_race_point( int site)
{
   int   role;

   role = (int) (intptr_t) mulle_thread_tss_get( role_key);
   if( ! role || (intptr_t) _mulle_atomic_pointer_read( &sites[ role]) != site)
      return;

   _mulle_atomic_pointer_write( &sites[ role], NULL);
   _mulle_atomic_pointer_write( &parked[ role], (void *) 1);
   while( ! _mulle_atomic_pointer_read( &released[ role]))
      mulle_thread_yield();
}


static mulle_thread_rval_t   worker( void *arg)
{
   size_t       i;
   struct job   *job = arg;

   mulle_aba_register();
   mulle_thread_tss_set( role_key, (void *) (intptr_t) job->role);
   job->p = _mulle_slab_alloc( job->arena, job->size, job->alignment);
   require( (uintptr_t) job->p % job->alignment == 0, "worker alignment");
   for( i = 0; i < job->size; i++)
      require( ! job->p[ i], "worker received dirty memory");
   memset( job->p, job->tag, job->size);
   mulle_thread_tss_set( role_key, NULL);
   mulle_aba_unregister();
   return( 0);
}


static void   start( struct job *job, struct mulle_slab *arena,
                      int role, int site, size_t size)
{
   job->arena     = arena;
   job->size      = size;
   job->alignment = 1;
   job->role      = role;
   job->tag       = (unsigned char) (0x30 + role);
   _mulle_atomic_pointer_write( &parked[ role], NULL);
   _mulle_atomic_pointer_write( &released[ role], NULL);
   _mulle_atomic_pointer_write( &sites[ role], (void *) (intptr_t) site);
   require( ! mulle_thread_create( worker, job, &job->thread), "thread create");
   while( ! _mulle_atomic_pointer_read( &parked[ role]))
      mulle_thread_yield();
}


static void   finish( struct job *job)
{
   _mulle_atomic_pointer_write( &released[ job->role], (void *) 1);
   mulle_thread_join( job->thread);
}


static void   check_bytes( unsigned char *p, size_t size, unsigned char tag)
{
   size_t   i;

   for( i = 0; i < size; i++)
      require( p[ i] == tag, "allocation contents changed");
}


static void   check_disjoint( void *a, size_t asize, void *b, size_t bsize)
{
   require( (uintptr_t) a + asize <= (uintptr_t) b ||
            (uintptr_t) b + bsize <= (uintptr_t) a, "overlapping allocations");
}


static void   check_in_page( struct _mulle_slabpage *page,
                              void *p, size_t size)
{
   uintptr_t   base;

   base = (uintptr_t) (page + 1);
   require( (uintptr_t) p >= base &&
            (uintptr_t) p + size <= base + page->_capacity, "wrong page bounds");
}


// For every reservation stage: compete in the same page, grow while there is
// room in the captured page, or exhaust that page before the worker resumes.
static void   reservation_stage( int stage, int action)
{
   struct mulle_slab         arena;
   unsigned char                        *b;
   unsigned char                        *c;
   struct job                           job;
   struct _mulle_slabpage   *old;
   unsigned char                        *prefix;
   size_t                               size;

   _mulle_slab_init( &arena, 128, NULL);
   prefix = _mulle_slab_alloc( &arena, 1, 1);
   *prefix = 0xAA;
   old = _mulle_atomic_pointer_read( &arena._active);
   start( &job, &arena, 1, stage, 16);

   c = NULL;
   switch( action)
   {
   case 0:
      size = 16;
      b    = _mulle_slab_alloc( &arena, size, 1);
      break;
   case 1:
      size = 256;
      b    = _mulle_slab_alloc( &arena, size, 1);
      break;
   default:
      size = (size_t) ((char *) (old + 1) + old->_capacity -
                         (char *) _mulle_atomic_pointer_read( &old->_current));
      b = _mulle_slab_alloc( &arena, size, 1);
      c = _mulle_slab_alloc( &arena, 17, 1);
      memset( c, 0xCC, 17);
      break;
   }
   memset( b, 0xBB, size);
   finish( &job);

   require( *prefix == 0xAA, "prefix overwritten");
   check_disjoint( prefix, 1, job.p, job.size);
   check_disjoint( b, size, job.p, job.size);
   check_bytes( b, size, 0xBB);
   check_bytes( job.p, job.size, job.tag);
   if( c)
   {
      check_disjoint( c, 17, job.p, job.size);
      check_bytes( c, 17, 0xCC);
   }
   if( action == 1 || stage == MULLE_SLAB_RACE_RESERVED)
      check_in_page( old, job.p, job.size);
   require( _mulle_slab_get_page_count( &arena) == (action ? 2 : 1),
            "unexpected growth after resuming reservation");
   _mulle_slab_done( &arena);
}


// A grower parked while holding _grow_lock must not block allocations that
// still fit, either in the old page or in the newly published page.
static void   growth_stage( int stage)
{
   struct mulle_slab         arena;
   unsigned char                        *b;
   struct job                           job;
   struct _mulle_slabpage   *old;
   unsigned char                        *prefix;

   _mulle_slab_init( &arena, 128, NULL);
   prefix = _mulle_slab_alloc( &arena, 97, 1);
   memset( prefix, 0xAA, 97);
   old = _mulle_atomic_pointer_read( &arena._active);
   start( &job, &arena, 1, stage, 64);

   b = _mulle_slab_alloc( &arena, 8, 1);
   memset( b, 0xBB, 8);
   if( stage != MULLE_SLAB_RACE_PUBLISHED)
      check_in_page( old, b, 8);
   finish( &job);

   if( stage == MULLE_SLAB_RACE_PUBLISHED)
      require( b == job.p + job.size, "published reservation was lost");
   check_disjoint( prefix, 97, job.p, job.size);
   check_disjoint( b, 8, job.p, job.size);
   check_bytes( prefix, 97, 0xAA);
   check_bytes( b, 8, 0xBB);
   check_bytes( job.p, job.size, job.tag);
   require( _mulle_slab_get_page_count( &arena) == 2, "growth count");
   _mulle_slab_done( &arena);
}


static void   competing_reservations( int stage)
{
   struct mulle_slab   arena;
   unsigned char                  *b;
   struct job                     jobs[ 2];

   _mulle_slab_init( &arena, 128, NULL);
   b = _mulle_slab_alloc( &arena, 1, 1);
   *b = 0xAA;
   start( &jobs[ 0], &arena, 1, stage, 16);
   start( &jobs[ 1], &arena, 2, stage, 16);
   // Both are paused at the same stage. A third allocation still completes.
   b = _mulle_slab_alloc( &arena, 16, 1);
   memset( b, 0xBB, 16);
   finish( &jobs[ 0]);
   finish( &jobs[ 1]);
   check_disjoint( jobs[ 0].p, 16, jobs[ 1].p, 16);
   check_disjoint( b, 16, jobs[ 0].p, 16);
   check_disjoint( b, 16, jobs[ 1].p, 16);
   check_bytes( b, 16, 0xBB);
   check_bytes( jobs[ 0].p, 16, jobs[ 0].tag);
   check_bytes( jobs[ 1].p, 16, jobs[ 1].tag);
   require( _mulle_slab_get_page_count( &arena) == 1, "CAS retry grew");
   _mulle_slab_done( &arena);
}


// A thread that observed NULL or an exhausted page must recheck _active after
// acquiring the grow lock, rather than needlessly adding another page.
static void   growth_recheck( int empty)
{
   struct mulle_slab   arena;
   unsigned char                  *b;
   struct job                     job;

   _mulle_slab_init( &arena, 128, NULL);
   if( ! empty)
      (void) _mulle_slab_alloc( &arena, 128, 1);
   start( &job, &arena, 1, empty ? MULLE_SLAB_RACE_PAGE
                                : MULLE_SLAB_RACE_GROW, 64);
   b = _mulle_slab_alloc( &arena, 64, 1);
   memset( b, 0xBB, 64);
   finish( &job);
   check_disjoint( b, 64, job.p, job.size);
   check_bytes( b, 64, 0xBB);
   check_bytes( job.p, job.size, job.tag);
   require( _mulle_slab_get_page_count( &arena) == (empty ? 1 : 2),
            "failed to recheck active page");
   _mulle_slab_done( &arena);
}


// A counting allocator exposes the pages the fixed arena allocates and frees,
// so the lost-CAS branch is proven to run and to release its private page.
struct counting_allocator
{
   struct mulle_allocator   allocator;
   int                      n_calloc;
   int                      n_free;
};


static void   *counting_calloc( size_t n, size_t size,
                                struct mulle_allocator *allocator)
{
   struct counting_allocator   *counting;

   counting = (struct counting_allocator *) allocator;
   counting->n_calloc++;
   return( mulle_allocator_stdlib.calloc( n, size, &mulle_allocator_stdlib));
}


static void   counting_free( void *block, struct mulle_allocator *allocator)
{
   struct counting_allocator   *counting;

   counting = (struct counting_allocator *) allocator;
   counting->n_free++;
   mulle_allocator_stdlib.free( block, &mulle_allocator_stdlib);
}


// A freeing reset leaves a fixed arena without a page. Two concurrent
// allocations then race to publish the replacement; the loser must free its
// private page and retry on the winner's page, never report exhaustion.
static void   fixed_publish( void)
{
   struct mulle_slab            arena;
   struct counting_allocator    counting;
   unsigned char               *b;
   struct job                   job;

   memset( &counting, 0, sizeof( counting));
   counting.allocator.calloc       = counting_calloc;
   counting.allocator.reallocarray = mulle_allocator_stdlib.reallocarray;
   counting.allocator.free         = counting_free;
   counting.allocator.fail         = mulle_allocation_fail;

   _mulle_slab_init_fixed( &arena, 4096, &counting.allocator);
   _mulle_slab_reset( &arena);
   counting.n_calloc = 0;
   counting.n_free   = 0;

   // Park the worker right before its CAS on _active.
   start( &job, &arena, 1, MULLE_SLAB_RACE_PUBLISH, 64);
   b = _mulle_slab_alloc( &arena, 64, 1);
   memset( b, 0xBB, 64);
   finish( &job);

   require( job.p != NULL, "fixed publish loser got no block");
   check_disjoint( b, 64, job.p, job.size);
   check_bytes( b, 64, 0xBB);
   check_bytes( job.p, job.size, job.tag);
   require( counting.n_calloc == 2, "loser did not build a private page");
   require( counting.n_free == 1, "loser leaked its private page");
   require( _mulle_slab_get_page_count( &arena) == 1, "fixed page count");
   _mulle_slab_done( &arena);
}


int   main( void)
{
   int   action;
   int   stage;

   require( ! mulle_thread_tss_create( NULL, &role_key), "tss create");
   mulle_aba_init( NULL);
   mulle_aba_register();

   for( stage = MULLE_SLAB_RACE_PAGE;
        stage <= MULLE_SLAB_RACE_RESERVED; stage++)
      for( action = 0; action < 3; action++)
         reservation_stage( stage, action);
   for( stage = MULLE_SLAB_RACE_GROW;
        stage <= MULLE_SLAB_RACE_PUBLISHED; stage++)
      growth_stage( stage);
   competing_reservations( MULLE_SLAB_RACE_RESERVE);
   competing_reservations( MULLE_SLAB_RACE_RESERVED);
   growth_recheck( 0);
   growth_recheck( 1);
   fixed_publish();

   mulle_aba_unregister();
   mulle_aba_done();
   mulle_thread_tss_free( role_key);
   puts( "OK");
   return( 0);
}
