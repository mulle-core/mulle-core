#include <mulle-slab/mulle-slab.h>

#include <stdio.h>
#include <stdalign.h>


#define N_THREADS     4
#define N_ALLOCS      10000


struct thread_info
{
   struct mulle_slab   *arena;
   int                             thread_id;
};


static mulle_thread_rval_t   alloc_thread( void *arg)
{
   struct thread_info   *info = arg;
   unsigned int         i;
   int                  *p;

   mulle_aba_register();

   for( i = 0; i < N_ALLOCS; i++)
   {
      p = _mulle_slab_alloc( info->arena, sizeof( int), alignof( int));
      if( ! p)
         abort();
      if( (uintptr_t) p % alignof( int) != 0)
         abort();
      *p = info->thread_id * N_ALLOCS + i;
   }

   mulle_aba_unregister();
   return( 0);
}


int  main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   mulle_thread_t                  threads[ N_THREADS];
   struct thread_info              infos[ N_THREADS];
   unsigned int                    i;

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, 4096, NULL);

   for( i = 0; i < N_THREADS; i++)
   {
      infos[ i].arena     = &arena;
      infos[ i].thread_id = i;
      if( mulle_thread_create( alloc_thread, &infos[ i], &threads[ i]))
         abort();
   }

   for( i = 0; i < N_THREADS; i++)
      mulle_thread_join( threads[ i]);

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "passed\n");
   return( 0);
}
