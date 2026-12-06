// Kept pages must retain their real capacities. Exercise an oversized first
// page and tiny normal pages, then reuse the exact working set after each
// exclusive lifecycle operation. Check every byte, not just the endpoints.
#include <mulle-slab/mulle-slab.h>

#include <stdio.h>


static const size_t   sizes[] = { 1019, 17, 2049, 17 };


static void   check_zero( unsigned char *p, size_t size)
{
   size_t   i;

   for( i = 0; i < size; i++)
      if( p[ i])
      {
         fprintf( stderr, "reused byte %zu/%zu is not zero\n", i, size);
         abort();
      }
}


int   main( void)
{
   struct mulle_slab   arena;
   unsigned int                    cycle;
   unsigned int                    i;
   unsigned char                   *original[ 4];
   unsigned char                   *p;

   mulle_aba_init( NULL);
   mulle_aba_register();
   mulle_slab_init( &arena, 17, NULL);

   // Empty lifecycle operations must leave a usable, empty arena.
   mulle_slab_rewind( &arena);
   mulle_slab_reset_keep_pages( &arena, 99);
   mulle_slab_reset_keep_percentage( &arena, 100);

   for( i = 0; i < 4; i++)
   {
      original[ i] = mulle_slab_alloc( &arena, sizes[ i], 1);
      check_zero( original[ i], sizes[ i]);
      memset( original[ i], 0xAB, sizes[ i]);
   }
   if( mulle_slab_get_page_count( &arena) != 4)
      abort();

   for( cycle = 0; cycle < 6; cycle++)
   {
      switch( cycle % 3)
      {
      case 0:
         mulle_slab_rewind( &arena);
         break;
      case 1:
         mulle_slab_reset_keep_pages( &arena, 99);
         break;
      case 2:
         mulle_slab_reset_keep_percentage( &arena, 101);
         break;
      }
      for( i = 0; i < 4; i++)
      {
         p = mulle_slab_calloc( &arena, sizes[ i], 1);
         if( p != original[ i])
            abort();
         check_zero( p, sizes[ i]);
         memset( p, 0xCD, sizes[ i]);
      }
      if( mulle_slab_get_page_count( &arena) != 4)
         abort();
   }

   mulle_slab_reset_keep_percentage( &arena, 26);
   if( mulle_slab_get_page_count( &arena) != 2)
      abort();
   for( i = 0; i < 2; i++)
   {
      p = mulle_slab_alloc( &arena, sizes[ i], 1);
      if( p != original[ i])
         abort();
      check_zero( p, sizes[ i]);
      memset( p, 0xEF, sizes[ i]);
   }

   // A request larger than a retained small page must use a larger page.
   mulle_slab_reset_keep_pages( &arena, 2);
   p = mulle_slab_alloc( &arena, 1019, 1);
   check_zero( p, 1019);
   p = mulle_slab_alloc( &arena, 4097, 256);
   if( (uintptr_t) p % 256)
      abort();
   check_zero( p, 4097);
   memset( p, 0x55, 4097);

   mulle_slab_reset_keep_percentage( &arena, 0);
   if( mulle_slab_get_page_count( &arena))
      abort();
   p = mulle_slab_alloc( &arena, 17, 1);
   check_zero( p, 17);
   mulle_slab_reset( &arena);
   if( mulle_slab_get_page_count( &arena))
      abort();

   mulle_slab_done( &arena);
   mulle_aba_unregister();
   mulle_aba_done();
   puts( "OK");
   return( 0);
}
