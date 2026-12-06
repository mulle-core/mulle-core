//
// Page growth / oversized allocation test (deterministic, single-threaded).
//
// Pins the exact points where the bump pointer crosses a page boundary:
//   - fill a page exactly and then one more byte (forces growth)
//   - request a block larger than page_size (dedicated oversized page)
//   - interleave small and oversized requests
//
// Every block is stamped and verified so that growth never reuses live memory.
//
#include <mulle-slab/mulle-slab.h>

#include <stdint.h>


#define PAGE_SIZE     1024


struct block
{
   unsigned char   *ptr;
   size_t          size;
   unsigned char   tag;
};


static struct block   blocks[ 4096];
static unsigned int   n_blocks;


static unsigned char   *
track( struct mulle_slab *arena, size_t size, unsigned char tag)
{
   unsigned char   *p;
   size_t          i;

   p = _mulle_slab_alloc( arena, size, 1);
   if( ! p)
      abort();
   for( i = 0; i < size; i++)
      p[ i] = tag;

   if( n_blocks >= 4096)
      abort();
   blocks[ n_blocks].ptr  = p;
   blocks[ n_blocks].size = size;
   blocks[ n_blocks].tag  = tag;
   n_blocks++;
   return( p);
}


static void
   verify( void)
{
   unsigned int   i;
   size_t         j;

   for( i = 0; i < n_blocks; i++)
   {
      for( j = 0; j < blocks[ i].size; j++)
      {
         if( blocks[ i].ptr[ j] != blocks[ i].tag)
         {
            fprintf( stderr, "corruption: block %u byte %zu\n", i, j);
            abort();
         }
      }
   }
}


int   main( int argc, char *argv[])
{
   struct mulle_slab   arena;
   unsigned char                   *p;
   unsigned int                    i;
   unsigned int                    start_pages;

   mulle_aba_init( NULL);
   mulle_aba_register();

   _mulle_slab_init( &arena, PAGE_SIZE, NULL);

   // Exact fit followed by one byte: the full block must not be overwritten.
   track( &arena, PAGE_SIZE, 0x91);
   if( _mulle_slab_get_page_count( &arena) != 1)
      abort();
   track( &arena, 1, 0x92);
   if( _mulle_slab_get_page_count( &arena) != 2)
      abort();
   verify();
   _mulle_slab_reset( &arena);
   n_blocks = 0;

   // fill the first page with small allocations that sum to just under a page
   // (each block also carries no header here; pure _alloc)
   start_pages = (unsigned int) _mulle_slab_get_page_count( &arena);

   // 8 * 100 = 800 bytes, still in page 0
   for( i = 0; i < 8; i++)
      track( &arena, 100, (unsigned char) (i + 1));
   if( _mulle_slab_get_page_count( &arena) != start_pages + 1)
   {
      fprintf( stderr, "expected exactly one page after 800 bytes\n");
      abort();
   }

   // now push over the boundary: 8 more * 100 = 1600 more bytes -> page 1+
   for( i = 0; i < 8; i++)
      track( &arena, 100, (unsigned char) (i + 20));
   if( _mulle_slab_get_page_count( &arena) < 2)
   {
      fprintf( stderr, "expected growth past page 0\n");
      abort();
   }

   // an oversized allocation (bigger than a page) must succeed
   p = track( &arena, PAGE_SIZE * 4 + 7, 0x55);
   if( ! p)
      abort();

   // and the arena keeps working afterwards
   track( &arena, 1, 0x77);
   track( &arena, PAGE_SIZE, 0x66);

   verify();

   _mulle_slab_done( &arena);

   mulle_aba_unregister();
   mulle_aba_done();

   printf( "OK\n");
   return( 0);
}
