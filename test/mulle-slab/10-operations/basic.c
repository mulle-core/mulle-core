#include <mulle-slab/mulle-slab.h>

#include <stdio.h>
#include <stdalign.h>


int  main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   struct mulle_allocator          *allocator;
   void                            *p;
   int                             *ip;
   char                            *s;
   unsigned int                    i;

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, 256, NULL);

   // basic alloc
   p = _mulle_slab_alloc( &arena, 64, 1);
   if( ! p)
      abort();

   // aligned alloc
   ip = _mulle_slab_alloc( &arena, sizeof( int) * 10, alignof( int));
   if( (uintptr_t) ip % alignof( int) != 0)
      abort();

   for( i = 0; i < 10; i++)
      ip[ i] = i + 1;
   for( i = 0; i < 10; i++)
   {
      if( ip[ i] != (int) i + 1)
         abort();
   }

   // memdup
   {
      int   src[ 4] = { 1, 2, 3, 4};
      int   *dup;

      dup = _mulle_slab_memdup( &arena, src, sizeof( src));
      if( dup == src)
         abort();
      for( i = 0; i < 4; i++)
         if( dup[ i] != src[ i])
            abort();
   }

   // strdup
   s = _mulle_slab_strdup( &arena, "VfL Bochum 1848");
   if( ! s || strcmp( s, "VfL Bochum 1848"))
      abort();

   // use as mulle_allocator
   allocator = _mulle_slab_as_allocator( &arena);

   p = _mulle_allocator_malloc( allocator, 128);
   if( ! p)
      abort();
   if( (uintptr_t) p % MULLE_SLAB_DEFAULT_ALIGNMENT != 0)
      abort();

   // calloc should zero (pages are calloc'd)
   ip = _mulle_allocator_calloc( allocator, 10, sizeof( int));
   for( i = 0; i < 10; i++)
   {
      if( ip[ i] != 0)
         abort();
   }

   // reallocarray grow preserves contents
   {
      int   *arr;
      int   *grown;

      arr = _mulle_allocator_reallocarray( allocator, NULL, 4, sizeof( int));
      for( i = 0; i < 4; i++)
         arr[ i] = (int) i + 10;

      grown = _mulle_allocator_reallocarray( allocator, arr, 8, sizeof( int));
      for( i = 0; i < 4; i++)
         if( grown[ i] != (int) i + 10)
            abort();
   }

   // free is no-op, should not crash
   _mulle_allocator_free( allocator, p);

   if( _mulle_slab_get_page_count( &arena) == 0)
      abort();

   // rewind keeps pages and makes the arena usable again
   _mulle_slab_rewind( &arena);
   ip = _mulle_slab_alloc( &arena, sizeof( int) * 10, alignof( int));
   for( i = 0; i < 10; i++)
   {
      if( ip[ i] != 0)
         abort();
   }

   // rewind must reuse kept pages across cycles and keep memory zeroed
   {
      unsigned int   cycle;
      size_t         pages_after_first;
      unsigned char  *blob;

      // fill several pages (page_size is 256)
      for( i = 0; i < 40; i++)
      {
         blob = _mulle_slab_alloc( &arena, 100, 1);
         memset( blob, 0xAB, 100);
      }
      pages_after_first = _mulle_slab_get_page_count( &arena);
      if( pages_after_first < 2)
         abort();

      for( cycle = 0; cycle < 5; cycle++)
      {
         _mulle_slab_rewind( &arena);

         // page count must not grow across rewinds (pages are reused)
         if( _mulle_slab_get_page_count( &arena) != pages_after_first)
            abort();

         for( i = 0; i < 40; i++)
         {
            blob = _mulle_slab_alloc( &arena, 100, 1);
            if( blob[ 0] != 0 || blob[ 99] != 0)
               abort();
            memset( blob, 0xCD, 100);
         }
      }
   }

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "passed\n");
   return( 0);
}
