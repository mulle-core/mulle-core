#include <mulle-storage/mulle-storage.h>

#include <stdio.h>
#include <string.h>
#include <stdalign.h>


//
// Test that freeing the last allocation reclaims space,
// while freeing non-last is a silent no-op.
//
int  main( int argc, char *argv[])
{
   struct mulle_arena       arena;
   struct mulle_allocator   *allocator;
   void                     *p;
   void                     *q;
   void                     *r;

   _mulle_arena_init( &arena, 256, NULL);
   allocator = _mulle_arena_get_allocator( &arena);

   // alloc + free last: should get same address back, and it must be zeroed
   p = _mulle_allocator_malloc( allocator, 32);
   memset( p, 0xFF, 32);
   _mulle_allocator_free( allocator, p);

   q = _mulle_allocator_malloc( allocator, 32);
   if( q != p)
      abort();  // space was reclaimed, same address reused
   {
      size_t   i;
      for( i = 0; i < 32; i++)
         if( ((unsigned char *) q)[ i])
            abort();   // reclaimed space must be zeroed
   }

   // alloc two things, free the first (not last): no reclaim
   p = _mulle_allocator_malloc( allocator, 32);
   q = _mulle_allocator_malloc( allocator, 32);
   _mulle_allocator_free( allocator, p);  // not last, no-op

   r = _mulle_allocator_malloc( allocator, 32);
   // r should NOT be p (p wasn't reclaimed)
   if( r == p)
      abort();

   // free the actual last, then alloc should reuse
   _mulle_allocator_free( allocator, r);
   q = _mulle_allocator_malloc( allocator, 32);
   if( q != r)
      abort();

   // double free of "last" should be no-op (last is NULL after first free)
   _mulle_allocator_free( allocator, q);
   _mulle_allocator_free( allocator, q);  // should not crash, q != NULL _last

   // in-place realloc must zero the newly exposed tail
   p = _mulle_arena_alloc( &arena, 16, 1);
   memset( p, 0xAA, 16);
   p = _mulle_arena_realloc( &arena, p, 16, 64, 1);
   {
      size_t   i;
      for( i = 16; i < 64; i++)
         if( ((unsigned char *) p)[ i])
            abort();   // realloc-grown tail must be zeroed
   }

   _mulle_arena_done( &arena);

   // after reset, reclaimed pages must be zeroed when handed out again
   _mulle_arena_init( &arena, 256, NULL);
   p = _mulle_arena_alloc( &arena, 128, 1);
   memset( p, 0x55, 128);
   q = _mulle_arena_alloc( &arena, 128, 1);
   memset( q, 0x55, 128);
   _mulle_arena_reset_keep_pages( &arena, 2);
   p = _mulle_arena_alloc( &arena, 128, 1);
   {
      size_t   i;
      for( i = 0; i < 128; i++)
         if( ((unsigned char *) p)[ i])
            abort();   // reused after reset must be zeroed
   }
   _mulle_arena_done( &arena);

   return( 0);
}
