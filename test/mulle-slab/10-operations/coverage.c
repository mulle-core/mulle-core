// Fill the remaining defensive branches of the arena API.
//
//   - NULL-safe wrappers accept a NULL arena and do nothing / return NULL
//   - _init maps a zero page size to the 4096 default
//   - _init / _init_fixed abort on an overflowing size (checked in a child)
//   - _try_alloc rejects an overflowing request with NULL
//   - invalid size/alignment aborts in _alloc, also without asserts
//   - the fatal fixed-mode _alloc lazily reallocates after a freeing reset
//   - mulle_slab_realloc is NULL-safe and rejects a zero new size
//
#include <mulle-slab/mulle-slab.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>


// Run body in a child and require it to die with SIGABRT.
static void   expect_abort( void (*body)( void *), void *arg)
{
   pid_t   pid;
   int     status;

   pid = fork();
   if( pid < 0)
      abort();
   if( pid == 0)
   {
      // Silence the abort message the failure handler prints.
      freopen( "/dev/null", "w", stderr);
      body( arg);
      _exit( 0);
   }
   if( waitpid( pid, &status, 0) != pid)
      abort();
   if( ! WIFSIGNALED( status) || WTERMSIG( status) != SIGABRT)
   {
      fprintf( stderr, "expected SIGABRT, got status %d\n", status);
      abort();
   }
}


struct init_args
{
   size_t   page_size;
};


static void   init_overflow( void *arg)
{
   struct init_args                *a = arg;
   struct mulle_slab   arena;

   _mulle_slab_init( &arena, a->page_size, NULL);
}


struct init_fixed_args
{
   size_t   capacity;
};


static void   init_fixed_zero( void *arg)
{
   struct init_fixed_args          *a = arg;
   struct mulle_slab   arena;

   _mulle_slab_init_fixed( &arena, a->capacity, NULL);
}


static void   init_fixed_overflow( void *arg)
{
   struct init_fixed_args          *a = arg;
   struct mulle_slab   arena;

   _mulle_slab_init_fixed( &arena, a->capacity, NULL);
}


static void   invalid_size( void *arg)
{
   struct mulle_slab   arena;

   _mulle_slab_init_fixed( &arena, 256, NULL);
   _mulle_slab_alloc( &arena, 0, 1);
}


static void   invalid_alignment( void *arg)
{
   struct mulle_slab   arena;

   _mulle_slab_init_fixed( &arena, 256, NULL);
   _mulle_slab_alloc( &arena, 8, 3);
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   struct init_args                iargs;
   struct init_fixed_args          fargs;
   unsigned char                   *p;
   unsigned char                   *q;
   void                            *r;

   mulle_aba_init( NULL);
   mulle_aba_register();

   // --- NULL-safe wrappers must tolerate a NULL arena ---------------------
   mulle_slab_init( NULL, 0, NULL);
   mulle_slab_init_fixed( NULL, 0, NULL);
   mulle_slab_done( NULL);
   mulle_slab_reset( NULL);
   mulle_slab_reset_keep_pages( NULL, 0);
   mulle_slab_reset_keep_percentage( NULL, 0);
   mulle_slab_rewind( NULL);

   if( mulle_slab_alloc( NULL, 1, 1) != NULL)
      abort();
   if( mulle_slab_try_alloc( NULL, 1, 1) != NULL)
      abort();
   if( mulle_slab_calloc( NULL, 1, 1) != NULL)
      abort();
   if( mulle_slab_memdup( NULL, "x", 1) != NULL)
      abort();
   if( mulle_slab_realloc( NULL, NULL, 0, 1, 1) != NULL)
      abort();
   if( mulle_slab_get_page_count( NULL) != 0)
      abort();
   if( mulle_slab_get_capacity( NULL) != 0)
      abort();

   // --- non-NULL wrappers forward to the real implementation --------------
   mulle_slab_init_fixed( &arena, 256, NULL);
   r = mulle_slab_try_alloc( &arena, 8, 1);
   if( ! r)
      abort();
   r = mulle_slab_memdup( &arena, "hello", 6);
   if( ! r)
      abort();
   // A zero new size is rejected and leaves the old block alone.
   if( mulle_slab_realloc( &arena, r, 6, 0, 1) != NULL)
      abort();
   q = mulle_slab_realloc( &arena, r, 6, 10, 1);
   if( ! q || memcmp( q, "hello", 6))
      abort();
   mulle_slab_done( &arena);

   // --- init defaults a zero page size to 4096 ----------------------------
   _mulle_slab_init( &arena, 0, NULL);
   p = _mulle_slab_alloc( &arena, 5000, 1);
   if( ! p)
      abort();
   _mulle_slab_done( &arena);

   // --- overflowing init sizes abort (child) ------------------------------
   iargs.page_size = (size_t) PTRDIFF_MAX;
   expect_abort( init_overflow, &iargs);

   fargs.capacity = 0;
   expect_abort( init_fixed_zero, &fargs);

   fargs.capacity = (size_t) PTRDIFF_MAX;
   expect_abort( init_fixed_overflow, &fargs);

   expect_abort( invalid_size, NULL);
   expect_abort( invalid_alignment, NULL);

   // --- try_alloc rejects an overflowing request with NULL -------------
   _mulle_slab_init_fixed( &arena, 256, NULL);
   if( _mulle_slab_try_alloc( &arena, (size_t) PTRDIFF_MAX, 1) != NULL)
      abort();
   if( _mulle_slab_try_alloc( &arena, (size_t) PTRDIFF_MAX - 64, 64) != NULL)
      abort();

   // --- fatal fixed _alloc lazily reallocates after a freeing reset -------
   // reset drops the page (frees it), so the next fatal _alloc must go through
   // the reallocation branch rather than the fast path.
   _mulle_slab_reset( &arena);
   r = _mulle_slab_alloc( &arena, 200, 1);
   if( ! r)
      abort();
   _mulle_slab_done( &arena);

   // Also exercise the fatal reallocation right after init when _active is
   // still NULL is impossible (init publishes the page), so a freeing reset is
   // the only path; the call above covers it. Verify reuse still works.
   _mulle_slab_init_fixed( &arena, 256, NULL);
   _mulle_slab_reset_keep_pages( &arena, 0);
   r = _mulle_slab_alloc( &arena, 200, 1);
   if( ! r)
      abort();
   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "passed\n");
   return( 0);
}
