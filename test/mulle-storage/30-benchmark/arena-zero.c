//
//  arena-zero.c
//  mulle-storage
//
//  Benchmark: is it a win for `mulle_arena` to tell the caller whether the
//  memory it just handed out is still zeroed, so the caller can skip its own
//  zero-fill (or skip clearing parts it is about to overwrite)?
//
//  Background
//  ----------
//  Fresh arena pages come from the VM zeroed (calloc/mmap), so the first
//  allocation out of a page is "free" zeroed memory. Once the arena has been
//  rewound (or pages are reused), that memory is dirty: the current code pays
//  to zero it again on every reclaim so that `_mulle_arena_calloc` keeps its
//  zeroed-memory promise.
//
//  Idea: instead of unconditionally zeroing reclaimed pages, expose a flag
//  "the block you got is already all-zero". A caller that has to initialize
//  its object anyway can then:
//
//     - at   0% fill: rely on the zeroed flag and do nothing
//     - at 50% fill: memset only the fields it does not write (or skip a
//                    defensive whole-struct memset)
//     - at 100% fill: write every field, ignore the flag
//
//  With dirty (non-zeroed) memory the caller must be told so it can clear
//  before a partial fill (otherwise gaps hold stale data). The interesting
//  question is whether the *avoided zeroing work* dominates the cost of
//  tracking + the occasional clear the caller still has to do.
//
//  What this file does
//  -------------------
//  It carries a LOCAL, self-contained copy of the arena logic (so we can
//  experiment with "dirty reclaim" without touching src/mulle-arena.h) that
//  additionally tracks, per rewind cycle, whether the handed-out bytes are
//  still zero. It then runs, for several node sizes and fill percentages:
//
//     malloc   + touch    : malloc + init(fill)           (baseline)
//     calloc   + touch    : calloc + init(fill)           (malloc that zeroes)
//     arena    + touch    : arena, dirty reclaim, always-zero reclaim
//                           forced (current semantics) + init(fill)
//     arenaZ   + touch    : arena, dirty reclaim, caller consults the
//                           "already zeroed" flag:
//                             fill==0  -> do nothing at all
//                             fill>0   -> clear non-written bytes if not
//                                         guaranteed zero, then write fill%
//
//  Two allocation regimes are benchmarked:
//
//     fresh     - a single pass over a large arena (first touch of pages, VM
//                 gives zeroed memory, nothing is reclaimed)
//     rewound   - the arena is filled once, `rewind`ed, and then filled again
//                 many times (steady state; this is where zeroing costs)
//
//  The printed table is informational. The test only FAILS if a correctness
//  invariant breaks: every allocation must end up with the exact bytes an
//  "init everything" build would produce (written fields = pattern, skipped
//  fields = zero), regardless of reclaim state or allocation size.
//
//  Timing numbers are noisy; compile with -O2 -DNDEBUG for release figures:
//     mulle-sde test --release run test/30-benchmark/arena-zero.c
//
#include <mulle-storage/mulle-storage.h>

#include <stdalign.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined( _WIN32)
# include <windows.h>
#else
# include <time.h>
#endif


/* ------------------------------------------------------------------ */
/* timing                                                             */
/* ------------------------------------------------------------------ */

static double   now_ns( void)
{
#if defined( _WIN32)
   LARGE_INTEGER  freq;
   LARGE_INTEGER  counter;

   QueryPerformanceFrequency( &freq);
   QueryPerformanceCounter( &counter);
   return( (double) counter.QuadPart * 1e9 / (double) freq.QuadPart);
#else
   struct timespec  ts;

   clock_gettime( CLOCK_MONOTONIC, &ts);
   return( (double) ts.tv_sec * 1e9 + (double) ts.tv_nsec);
#endif
}


/* ------------------------------------------------------------------ */
/* a minimal arena with explicit zero-state tracking                   */
/*                                                                     */
/* This is a deliberately small re-implementation, NOT the shipping    */
/* header. It models exactly the behaviour we are investigating:       */
/*   - pages are obtained zeroed (VM guarantee)                        */
/*   - on rewind/reclaim the memory is dirty                           */
/*   - ZEROING mode: reclaim clears the page, handouts report zeroed   */
/*   - DIRTY mode:   reclaim does not clear, handouts report the truth */
/* ------------------------------------------------------------------ */

#define ZPAGE_DEFAULT   4096

struct zarena
{
   struct mulle_allocator   *allocator;
   char                    **pages;
   size_t                   page_count;
   size_t                   page_cap;
   size_t                   page_size;

   size_t                   page_index;
   char                    *current;
   char                    *sentinel;
   char                    *last;      // start of last raw block (header)
   size_t                   last_size; // size (incl header) of last block

   size_t                   *used;     // per-page high-water dirtied bytes
   size_t                   used_cap;
   char                     *fresh;    // per-page: never yet written since calloc

   int                      zeroing;   // 1 = zero dirty prefix on reclaim
};


static void   zarena_init( struct zarena *za, size_t page_size,
                           struct mulle_allocator *allocator, int zeroing)
{
   memset( za, 0, sizeof( *za));
   if( ! page_size)
      page_size = ZPAGE_DEFAULT;
   if( ! allocator)
      allocator = &mulle_allocator_default;
   za->allocator = allocator;
   za->page_size = page_size;
   za->zeroing   = zeroing;
}


static void   zarena_page_new( struct zarena *za, size_t min_size)
{
   size_t   actual;
   size_t   n;
   char     *page;

   actual = za->page_size;

   // if we have pre-existing pages from a previous cycle (kept on rewind),
   // advance into the next one instead of allocating
   n = za->page_count;
   if( min_size <= actual && za->page_index + 1 < n)
   {
      size_t   used;

      za->page_index++;
      page = za->pages[ za->page_index];
      used = (za->page_index < za->used_cap) ? za->used[ za->page_index] : 0;
      if( za->zeroing && used)
      {
         memset( page, 0, used);
         za->used[ za->page_index] = 0;
      }
      za->current  = page;
      za->sentinel = page + actual;
      return;
   }

   if( min_size > actual)
      actual = min_size;

   // fresh page: the VM gives us zeroed memory
   page = _mulle_allocator_calloc( za->allocator, 1, actual);

   if( za->page_count == za->page_cap)
   {
      za->page_cap = za->page_cap ? za->page_cap * 2 : 8;
      za->pages    = _mulle_allocator_realloc( za->allocator, za->pages,
                                               za->page_cap * sizeof( char *));
   }
   za->pages[ za->page_count++] = page;

   za->page_index = za->page_count - 1;

   if( za->page_index >= za->used_cap)
   {
      size_t   newcap;
      size_t   *grown;

      newcap = za->used_cap ? za->used_cap * 2 : 8;
      while( newcap <= za->page_index)
         newcap *= 2;
      grown = _mulle_allocator_realloc( za->allocator, za->used,
                                        newcap * sizeof( size_t));
      memset( &grown[ za->used_cap], 0, (newcap - za->used_cap) * sizeof( size_t));
      za->used     = grown;
      za->fresh    = _mulle_allocator_realloc( za->allocator, za->fresh, newcap);
      memset( &za->fresh[ za->used_cap], 1, newcap - za->used_cap);
      za->used_cap = newcap;
   }

   za->current  = page;
   za->sentinel = page + actual;
}


//
// raw bump allocation, alignment 1, no size header
// returns whether the whole block is still zeroed
//
static void   *zarena_alloc_raw( struct zarena *za, size_t size, int *zeroed)
{
   char     *p;
   char     *end;
   size_t   idx;
   size_t   used;

   p   = za->current;
   end = p + size;

   if( end > za->sentinel || ! za->sentinel)
   {
      zarena_page_new( za, size);
      p   = za->current;
      end = p + size;
   }

   za->current   = end;
   za->last      = p;
   za->last_size = size;

   idx  = za->page_index;
   used = (size_t) (end - za->pages[ idx]);
   if( idx < za->used_cap && used > za->used[ idx])
      za->used[ idx] = used;
   if( idx < za->used_cap)
      za->fresh[ idx] = 0;   // page is dirtied from now on

   // A block is guaranteed zeroed if either we are in zeroing mode (reclaims
   // cleared the page) or the page has never been written since it was
   // obtained fresh from calloc.
   if( zeroed)
      *zeroed = za->zeroing || (idx < za->used_cap ? za->fresh[ idx] : 1);

   return( p);
}


static void   zarena_rewind( struct zarena *za)
{
   size_t   i;

   if( ! za->page_count)
   {
      za->current = za->sentinel = za->last = NULL;
      za->page_index = 0;
      return;
   }

   if( za->zeroing)
   {
      // lazily: only page 0 is cleared up front, the rest when reclaimed
      if( za->used_cap && za->used[ 0])
      {
         memset( za->pages[ 0], 0, za->used[ 0]);
         za->used[ 0] = 0;
      }
   }
   // in DIRTY mode we leave the pages dirty; the `fresh` flags already say so

   za->current    = za->pages[ 0];
   za->sentinel   = za->pages[ 0] + za->page_size;
   za->page_index = 0;
   za->last       = NULL;
   za->last_size  = 0;
}


static void   zarena_done( struct zarena *za)
{
   size_t   i;

   for( i = 0; i < za->page_count; i++)
      _mulle_allocator_free( za->allocator, za->pages[ i]);
   if( za->pages)
      _mulle_allocator_free( za->allocator, za->pages);
   if( za->used)
      _mulle_allocator_free( za->allocator, za->used);
   if( za->fresh)
      _mulle_allocator_free( za->allocator, za->fresh);
   za->pages      = NULL;
   za->page_count = 0;
   za->page_cap   = 0;
   za->used       = NULL;
   za->fresh      = NULL;
   za->used_cap   = 0;
}


/* ------------------------------------------------------------------ */
/* node payload and "init with fill%"                                 */
/* ------------------------------------------------------------------ */

//
// We model an object of `size` bytes split into 64-bit words. A fill
// percentage F means: write pattern into the first F% of the words (the
// "written fields"); the remaining words are fields the caller leaves as-is
// and expects to read back as zero.
//
#define WORDLESS_SUM   0x9E3779B97F4A7C15ULL


static void   node_fill( char *p, size_t size, unsigned int percent)
{
   size_t   words;
   size_t   write_words;
   size_t   i;
   uint64_t value;

   words       = size / sizeof( uint64_t);
   write_words = (words * percent + 99) / 100;   // ceil
   value       = WORDLESS_SUM ^ (uint64_t) percent;

   for( i = 0; i < write_words; i++)
      ((uint64_t *) p)[ i] = value;
}


static void   node_check( char *p, size_t size, unsigned int percent)
{
   size_t   words;
   size_t   write_words;
   size_t   i;
   uint64_t value;

   words       = size / sizeof( uint64_t);
   write_words = (words * percent + 99) / 100;
   value       = WORDLESS_SUM ^ (uint64_t) percent;

   for( i = 0; i < write_words; i++)
      if( ((uint64_t *) p)[ i] != value)
         abort();
   for( ; i < words; i++)
      if( ((uint64_t *) p)[ i] != 0)
         abort();
}


//
// THE CALLER. This is the code whose shape changes based on the zeroed flag.
// `zeroed` is what a "did you give me zeroed memory?" query would return.
//
static void   caller_init( char *p, size_t size, unsigned int percent, int zeroed)
{
   if( ! percent)
   {
      // nothing to write; only need a clear if the memory is not known-zero
      if( ! zeroed)
         memset( p, 0, size);
      return;
   }
   if( percent >= 100)
   {
      // we overwrite everything; zero state is irrelevant
      node_fill( p, size, percent);
      return;
   }
   // partial fill: we write a prefix and leave a tail. If the memory is
   // known-zero the tail is already zero. If not, clear only the tail we are
   // not going to overwrite (not the whole object) before writing the prefix.
   if( ! zeroed)
   {
      size_t   words;
      size_t   write_words;

      words       = size / sizeof( uint64_t);
      write_words = (words * percent + 99) / 100;
      memset( p + write_words * sizeof( uint64_t), 0,
              size - write_words * sizeof( uint64_t));
   }
   node_fill( p, size, percent);
}


/* ------------------------------------------------------------------ */
/* benchmark drivers                                                  */
/* ------------------------------------------------------------------ */

static size_t   g_page_size = 0;    // 0 => default


struct run_stats
{
   double   total_ns;
   size_t   allocs;
};


//
// mode selectors
//
enum run_mode
{
   MODE_MALLOC,      // malloc + caller_init (told zeroed=0)
   MODE_CALLOC,      // calloc + caller_init (told zeroed=1, no memset needed)
   MODE_ARENA_ZERO,  // zarena zeroing=1 (current semantics), caller told zeroed=1
   MODE_ARENA_DIRTY, // zarena zeroing=0, caller told the real zero state
   MODE_ARENA_REAL   // the actual src/mulle-arena.h (cross-check only)
};


//
// fresh pass: allocate `count` nodes of `size`, init each, check, then done.
// Returns ns. Also verifies correctness.
//
static double   pass_fresh( enum run_mode mode, size_t size, unsigned int percent,
                            size_t count)
{
   struct zarena           za;
   struct mulle_arena      real;
   struct mulle_allocator  *allocator;
   void                    **v;
   size_t                  i;
   double                  t0, t1;

   allocator = &mulle_allocator_default;
   v = _mulle_allocator_malloc( allocator, count * sizeof( void *));

   if( mode == MODE_ARENA_ZERO || mode == MODE_ARENA_DIRTY)
      zarena_init( &za, g_page_size, allocator, mode == MODE_ARENA_ZERO);
   if( mode == MODE_ARENA_REAL)
      _mulle_arena_init( &real, g_page_size, allocator);

   t0 = now_ns();
   for( i = 0; i < count; i++)
   {
      char  *p;
      int   zeroed = 0;

      switch( mode)
      {
      case MODE_MALLOC:
         p = _mulle_allocator_malloc( allocator, size);
         break;
      case MODE_CALLOC:
         p = _mulle_allocator_calloc( allocator, 1, size);
         zeroed = 1;
         break;
      case MODE_ARENA_REAL:
         p = _mulle_arena_alloc( &real, size, 1);
         zeroed = 1;      // the real arena always hands out zeroed memory
         break;
      default:
         p = zarena_alloc_raw( &za, size, &zeroed);
         break;
      }
      caller_init( p, size, percent, zeroed);
      v[ i] = p;
   }
   t1 = now_ns();

   for( i = 0; i < count; i++)
      node_check( v[ i], size, percent);

   switch( mode)
   {
   case MODE_MALLOC:
   case MODE_CALLOC:
      for( i = 0; i < count; i++)
         _mulle_allocator_free( allocator, v[ i]);
      break;
   case MODE_ARENA_REAL:
      _mulle_arena_done( &real);
      break;
   default:
      zarena_done( &za);
      break;
   }
   _mulle_allocator_free( allocator, v);

   return( t1 - t0);
}


//
// rewound pass: fill `count` nodes, rewind, repeat `cycles` times, using the
// final cycle's nodes for a correctness check. This is the steady state where
// page reuse makes zero state interesting.
//
static double   pass_rewound( enum run_mode mode, size_t size, unsigned int percent,
                              size_t count, size_t cycles)
{
   struct zarena           za;
   struct mulle_arena      real;
   struct mulle_allocator  *allocator;
   void                    **v;
   size_t                  cycle, i;
   double                  t0, t1;

   allocator = &mulle_allocator_default;
   v = _mulle_allocator_malloc( allocator, count * sizeof( void *));

   if( mode == MODE_ARENA_ZERO || mode == MODE_ARENA_DIRTY)
      zarena_init( &za, g_page_size, allocator, mode == MODE_ARENA_ZERO);
   if( mode == MODE_ARENA_REAL)
      _mulle_arena_init( &real, g_page_size, allocator);

   t0 = now_ns();
   for( cycle = 0; cycle < cycles; cycle++)
   {
      for( i = 0; i < count; i++)
      {
         char  *p;
         int   zeroed = 0;

         switch( mode)
         {
         case MODE_MALLOC:
            p = _mulle_allocator_malloc( allocator, size);
            break;
         case MODE_CALLOC:
            p = _mulle_allocator_calloc( allocator, 1, size);
            zeroed = 1;
            break;
         case MODE_ARENA_REAL:
            p = _mulle_arena_alloc( &real, size, 1);
            zeroed = 1;      // the real arena always hands out zeroed memory
            break;
         default:
            p = zarena_alloc_raw( &za, size, &zeroed);
            break;
         }
         caller_init( p, size, percent, zeroed);
         v[ i] = p;
      }

      // verify this cycle's nodes are correct
      for( i = 0; i < count; i++)
         node_check( v[ i], size, percent);

      switch( mode)
      {
      case MODE_MALLOC:
      case MODE_CALLOC:
         for( i = 0; i < count; i++)
            _mulle_allocator_free( allocator, v[ i]);
         break;
      case MODE_ARENA_REAL:
         _mulle_arena_rewind( &real);
         break;
      default:
         zarena_rewind( &za);
         break;
      }
   }
   t1 = now_ns();

   if( mode == MODE_ARENA_ZERO || mode == MODE_ARENA_DIRTY)
      zarena_done( &za);
   if( mode == MODE_ARENA_REAL)
      _mulle_arena_done( &real);
   _mulle_allocator_free( allocator, v);

   return( t1 - t0);
}


/* ------------------------------------------------------------------ */
/* calibration                                                        */
/* ------------------------------------------------------------------ */

#define REPEATS   3

static double   min_of_repeats_fresh( enum run_mode mode, size_t size,
                                      unsigned int percent, size_t count)
{
   double   best = 1e300;
   int      r;

   for( r = 0; r < REPEATS; r++)
   {
      double  t = pass_fresh( mode, size, percent, count);

      if( t < best)
         best = t;
   }
   return( best / (double) count);
}


static double   min_of_repeats_rewound( enum run_mode mode, size_t size,
                                        unsigned int percent, size_t count,
                                        size_t cycles)
{
   double   best = 1e300;
   int      r;

   for( r = 0; r < REPEATS; r++)
   {
      double  t = pass_rewound( mode, size, percent, count, cycles);

      if( t < best)
         best = t;
   }
   return( best / (double) (count * cycles));
}


/* ------------------------------------------------------------------ */
/* main                                                               */
/* ------------------------------------------------------------------ */

//
// Tuned so the whole thing stays cheap even under valgrind, but gives
// representative release numbers natively.
//
// mulle-test defines MULLE_TEST_VALGRIND when it wraps the executable in
// valgrind. Valgrind is 30-50x slower, so shrink the workload there: the
// correctness invariants are still checked for every size and fill ratio, only
// the (meaningless) timing table gets less data. Without this the benchmark
// exceeds mulle-test's 360 second per-test timeout.
//
#ifdef MULLE_TEST_VALGRIND
# define FRESH_COUNT     20000UL
# define REWOUND_CYCLES  12UL
#else
# define FRESH_COUNT     200000UL
# define REWOUND_CYCLES  120UL
#endif
#define REWOUND_COUNT   16384UL       // fits comfortably in a few pages

static void   print_header( const char *regime, size_t size)
{
   printf( "\n== %s, node size %zu, page size %zu ==\n",
           regime, size, (size_t) (g_page_size ? g_page_size : ZPAGE_DEFAULT));
   printf( "%-6s %10s %10s %10s %10s %12s\n",
           "fill%", "malloc", "calloc", "arenaZ", "arenaD", "ZvsD");
}


int  main( int argc, char *argv[])
{
   size_t          sizes[] = { 16, 32, 64, 128, 256 };
   unsigned int    percents[] = { 0, 25, 50, 75, 100 };
   size_t          si, pi;

   (void) argc;
   (void) argv;

   printf( "arena zero-state benchmark (min of %d runs)\n", REPEATS);
   printf( "fill%% = fraction of the object the caller writes; the rest it "
           "expects to read as zero\n");
   printf( "arenaZ = zero-on-reclaim (current semantics), arenaD = dirty "
           "reclaim + caller consults zero flag\n");
#if defined( NDEBUG)
   printf( "build mode: release (NDEBUG)\n");
#else
   printf( "build mode: debug - numbers dominated by asserts; use "
           "`mulle-sde test --release run ...` for real figures\n");
#endif
   printf( "numbers are ns per node (allocation + caller init), lower is better\n");

   for( si = 0; si < sizeof( sizes) / sizeof( sizes[ 0]); si++)
   {
      size_t  size = sizes[ si];

      /* fresh regime */
      print_header( "fresh pages (VM zeroed, no reclaim)", size);
      for( pi = 0; pi < sizeof( percents) / sizeof( percents[ 0]); pi++)
      {
         unsigned int   pct = percents[ pi];
         double         m, c, az, ad;

         m  = min_of_repeats_fresh( MODE_MALLOC,      size, pct, FRESH_COUNT);
         c  = min_of_repeats_fresh( MODE_CALLOC,      size, pct, FRESH_COUNT);
         az = min_of_repeats_fresh( MODE_ARENA_ZERO,  size, pct, FRESH_COUNT);
         ad = min_of_repeats_fresh( MODE_ARENA_DIRTY, size, pct, FRESH_COUNT);

         printf( "%-6u %10.1f %10.1f %10.1f %10.1f %11.2fx\n",
                 pct, m, c, az, ad, az / ad);
      }

      /* rewound regime */
      print_header( "rewound (steady state, pages reused)", size);
      for( pi = 0; pi < sizeof( percents) / sizeof( percents[ 0]); pi++)
      {
         unsigned int   pct = percents[ pi];
         double         m, c, az, ad;

         m  = min_of_repeats_rewound( MODE_MALLOC,      size, pct, REWOUND_COUNT, REWOUND_CYCLES);
         c  = min_of_repeats_rewound( MODE_CALLOC,      size, pct, REWOUND_COUNT, REWOUND_CYCLES);
         az = min_of_repeats_rewound( MODE_ARENA_ZERO,  size, pct, REWOUND_COUNT, REWOUND_CYCLES);
         ad = min_of_repeats_rewound( MODE_ARENA_DIRTY, size, pct, REWOUND_COUNT, REWOUND_CYCLES);

         printf( "%-6u %10.1f %10.1f %10.1f %10.1f %11.2fx\n",
                 pct, m, c, az, ad, az / ad);
      }
   }

   //
   // Cross-check: the local `arenaZ` model against the *actual* shipping
   // src/mulle-arena.h. If the model is faithful, the two columns should track
   // each other closely (same shape, same relative ordering). A large, uniform
   // divergence would mean the model does not represent the real code.
   //
   printf( "\ncross-check: arenaZ model vs real mulle-arena.h (rewound, min of %d)\n", REPEATS);
   printf( "%-6s %8s %10s %10s %10s\n", "size", "fill%", "modelZ", "realZ", "real/model");
   for( si = 0; si < sizeof( sizes) / sizeof( sizes[ 0]); si++)
   {
      size_t  size = sizes[ si];

      for( pi = 0; pi < sizeof( percents) / sizeof( percents[ 0]); pi++)
      {
         unsigned int   pct = percents[ pi];
         double         mz, rz;

         mz = min_of_repeats_rewound( MODE_ARENA_ZERO, size, pct, REWOUND_COUNT, REWOUND_CYCLES);
         rz = min_of_repeats_rewound( MODE_ARENA_REAL, size, pct, REWOUND_COUNT, REWOUND_CYCLES);

         printf( "%-6zu %8u %10.1f %10.1f %9.2fx\n",
                 size, pct, mz, rz, rz / mz);
      }
   }

   printf( "\narena-zero benchmark OK\n");
   return( 0);
}
