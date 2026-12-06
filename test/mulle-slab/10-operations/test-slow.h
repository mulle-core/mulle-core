//
// test-slow.h - shared helpers for the mulle-slab tests.
//
// Mirrors the conventions used by mulle-concurrent's tests: detect valgrind
// (cooperative scheduling, so scale down), and size the thread count to the
// number of online CPUs so we do not oversubscribe small CI runners.
//
#ifndef test_slow_h__
#define test_slow_h__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# include <windows.h>
#else
# include <unistd.h>
#endif


static inline unsigned int
   test_number_of_cpus( void)
{
#ifdef _WIN32
   SYSTEM_INFO   info;

   GetSystemInfo( &info);
   return( (unsigned int) info.dwNumberOfProcessors);
#else
   long   n;

   n = sysconf( _SC_NPROCESSORS_ONLN);
   if( n < 1)
      return( 1);
   return( (unsigned int) n);
#endif
}


//
// Detect a "slow" environment (valgrind or MULLE_TEST_VALGRIND). Called once
// from main so the /proc/self/maps read never lands in a hot loop.
//
static inline int
   test_is_slow( void)
{
   if( getenv( "MULLE_TEST_VALGRIND"))
      return( 1);
#ifdef __linux__
   {
      FILE   *f;
      char   line[ 256];

      f = fopen( "/proc/self/maps", "r");
      if( f)
      {
         while( fgets( line, sizeof( line), f))
            if( strstr( line, "vgpreload"))
            {
               fclose( f);
               return( 1);
            }
         fclose( f);
      }
   }
#endif
   return( 0);
}


//
// Pick a thread count that does not oversubscribe the machine, and is tiny
// under valgrind (thread creation/join is expensive there).
//
static inline unsigned int
   test_thread_count( unsigned int wanted, int slow)
{
   unsigned int   cpus;

   if( slow)
      return( wanted > 2 ? 2 : wanted);
   cpus = test_number_of_cpus();
   if( wanted > cpus)
      wanted = cpus;
   if( wanted < 1)
      wanted = 1;
   return( wanted);
}


// cheap per-thread randomness (xorshift64star), same as mulle-concurrent
static inline uint64_t
   test_xorshift64star( uint64_t *x)
{
   *x ^= *x >> 12;
   *x ^= *x << 25;
   *x ^= *x >> 27;
   return( *x * 0x2545F4914F6CDD1DULL);
}

#endif
