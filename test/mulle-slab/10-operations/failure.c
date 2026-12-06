// Custom allocator vectors must reject zero-sized arrays and size overflow.
// Failure is inherited from the backing allocator and invalid requests must
// not leave the growth mutex held: allocate again after every rejection.
#include <mulle-slab/mulle-slab.h>

#include <setjmp.h>
#include <stdio.h>


static struct mulle_slab   arena;
static struct mulle_allocator         *failed_allocator;
static jmp_buf                        failure;


MULLE_C_NO_RETURN
static void   observed_fail( struct mulle_allocator *allocator,
                              void *block, size_t size)
{
   (void) block;
   (void) size;
   failed_allocator = allocator;
   longjmp( failure, 1);
}


static void   reject_request( unsigned int which)
{
   struct mulle_allocator   *allocator;

   allocator        = _mulle_slab_as_allocator( &arena);
   failed_allocator = NULL;
   if( ! setjmp( failure))
   {
      switch( which)
      {
      case 0:
         (void) _mulle_allocator_calloc( allocator, 0, 1);
         break;
      case 1:
         (void) _mulle_allocator_reallocarray( allocator, NULL, 1, 0);
         break;
      case 2:
         (void) _mulle_allocator_calloc( allocator, SIZE_MAX, 2);
         break;
      case 3:
         (void) _mulle_allocator_reallocarray( allocator, NULL, SIZE_MAX, 2);
         break;
      case 4:
         (void) _mulle_allocator_malloc( allocator, SIZE_MAX);
         break;
      case 5:
         (void) _mulle_slab_alloc( &arena, SIZE_MAX, 1);
         break;
      default:
         (void) _mulle_slab_alloc( &arena, (size_t) PTRDIFF_MAX, 128);
         break;
      }
      fprintf( stderr, "invalid request %u returned\n", which);
      abort();
   }
   if( failed_allocator != allocator)
      abort();

   // Force growth rather than merely testing a still-usable fast path.
   _mulle_slab_reset( &arena);
   (void) _mulle_slab_alloc( &arena, 1, 1);
}


int   main( void)
{
   struct mulle_allocator   backing;
   unsigned int             i;

   backing      = mulle_allocator_stdlib;
   backing.fail = observed_fail;
   mulle_aba_init( NULL);
   mulle_aba_register();
   mulle_allocator_set_aba( &backing, mulle_aba_get_global(), _mulle_aba_free_owned_pointer);
   _mulle_slab_init( &arena, 128, &backing);
   if( arena.allocator.fail != observed_fail)
      abort();
   if( arena.allocator.abafree != backing.abafree)
      abort();
   if( arena.allocator.aba != backing.aba)
      abort();
   for( i = 0; i < 7; i++)
      reject_request( i);
   _mulle_slab_done( &arena);

   backing.fail = NULL;
   _mulle_slab_init( &arena, 128, &backing);
   if( arena.allocator.fail != mulle_allocation_fail)
      abort();
   if( arena.allocator.abafree != backing.abafree)
      abort();
   if( arena.allocator.aba != backing.aba)
      abort();
   _mulle_slab_done( &arena);
   mulle_aba_unregister();
   mulle_aba_done();
   puts( "OK");
   return( 0);
}
