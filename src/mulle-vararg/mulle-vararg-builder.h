//
//  mulle-vararg-builder.h
//  mulle-vararg
//
//  Copyright (c) 2018 Nat! - Mulle kybernetiK.
//  All rights reserved.
//
//
//  Redistribution and use in source and binary forms, with or without
//  modification, are permitted provided that the following conditions are met:
//
//  Redistributions of source code must retain the above copyright notice, this
//  list of conditions and the following disclaimer.
//
//  Redistributions in binary form must reproduce the above copyright notice,
//  this list of conditions and the following disclaimer in the documentation
//  and/or other materials provided with the distribution.
//
//  Neither the name of Mulle kybernetiK nor the names of its contributors
//  may be used to endorse or promote products derived from this software
//  without specific prior written permission.
//
//  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
//  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
//  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
//  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
//  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
//  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
//  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
//  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
//  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
//  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
//  POSSIBILITY OF SUCH DAMAGE.
//
#ifndef mulle_vararg_builder_h__
#define mulle_vararg_builder_h__

#include "mulle-align.h"
#include "mulle-vararg.h"

#include <mulle-allocator/mulle-allocator.h>

#include <string.h>


/* Sketched out: an idea for a vararg builder.
 * The builder function returns the address to push the next argument unto.
 * It's the callers responsibility to:
 * * remember the start of the vararg buffer
 * * ensure that the buffer is large enough (tricky!)
 * * use the returned value as the first argument next time
 *
 * Intended use:
 *
 * #define size                                                            \
 *     mulle_vararg_builderbuffer_n( mulle_vararg_sizeof_integer( int) +   \
 *                                   mulle_vararg_sizeof_integer( long))
 * mulle_vararg_builderbuffer_t  buf[ size];
 * mulle_vararg_list             varargs = mulle_vararg_list_make( buf);
 * mulle_vararg_list             p = varargs;
 *
 * mulle_vararg_push_integer( p, 18);
 * mulle_vararg_push_integer( p, 48L);
 * mulle_mvsprintf( buffer, "%d %ld", varargs);
 */

// use long double for alignment (must satisfy alignof(long double))
typedef long double   mulle_vararg_builderbuffer_t;


#define mulle_vararg_builderbuffer_n( n)  \
   (((n) + sizeof( mulle_vararg_builderbuffer_t) - 1) / sizeof( mulle_vararg_builderbuffer_t))


#define _mulle_vararg_push( ap, type, value)                      \
do                                                                \
{                                                                 \
   ap.p             = mulle_pointer_align( ap.p, alignof( type)); \
   *((type *) ap.p) = value;                                      \
   ap.p             = &((char *) ap.p)[ sizeof( type)];           \
}                                                                 \
while( 0)                                                         \


/* Only types that C would promote to int (i.e. those smaller than int) get
 * an int slot. Everything else keeps its own type, size and alignment. This
 * mirrors mulle_vararg_next_integer, which also uses the actual type for
 * anything that does not fit into an int.
 */
#define mulle_vararg_sizeof_integer( type)          \
   ((sizeof( type) < sizeof( int))                  \
   ? sizeof( int)                                   \
   : sizeof( type))

#define mulle_vararg_alignof_integer( type)         \
   ((sizeof( type) < sizeof( int))                  \
   ? alignof( int)                                  \
   : alignof( type))

#define mulle_vararg_sizeof_fp( type)               \
   ((sizeof( type) <= sizeof( double))              \
   ? sizeof( double)                                \
   : sizeof( long double))

#define mulle_vararg_alignof_fp( type)              \
   ((sizeof( type) <= sizeof( double))              \
   ? alignof( double)                               \
   : alignof( long double))

#define mulle_vararg_sizeof_pointer( type)          \
   sizeof( void *)                                  \

#define mulle_vararg_alignof_pointer( type)         \
   alignof( void *)                                 \

#define mulle_vararg_sizeof_functionpointer( type)  \
   sizeof( void (*)( void))                         \

#define mulle_vararg_alignof_functionpointer( type) \
   alignof( void (*)( void))                        \

#define mulle_vararg_sizeof_struct( type)           \
   sizeof( type)                                    \

#define mulle_vararg_alignof_struct( type)          \
   alignof( type)                                   \


#define mulle_vararg_sizeof_char()               mulle_vararg_sizeof_integer( char)
#define mulle_vararg_sizeof_short()              mulle_vararg_sizeof_integer( short)
#define mulle_vararg_sizeof_int()                mulle_vararg_sizeof_integer( int)
#define mulle_vararg_sizeof_long()               mulle_vararg_sizeof_integer( long)
#define mulle_vararg_sizeof_longlong()           mulle_vararg_sizeof_integer( long long)
#define mulle_vararg_sizeof_int32()              mulle_vararg_sizeof_integer( int32_t)
#define mulle_vararg_sizeof_int64()              mulle_vararg_sizeof_integer( int64_t)

#define mulle_vararg_sizeof_unsignedchar()       mulle_vararg_sizeof_integer( unsigned char)
#define mulle_vararg_sizeof_unsignedshort()      mulle_vararg_sizeof_integer( unsigned short)
#define mulle_vararg_sizeof_unsignedint()        mulle_vararg_sizeof_integer( unsigned int)
#define mulle_vararg_sizeof_unsignedlong()       mulle_vararg_sizeof_integer( unsigned long)
#define mulle_vararg_sizeof_unsignedlonglong()   mulle_vararg_sizeof_integer( unsigned long long)
#define mulle_vararg_sizeof_uint32()             mulle_vararg_sizeof_integer( uint32_t)
#define mulle_vararg_sizeof_uint64()             mulle_vararg_sizeof_integer( uint64_t)

#define mulle_vararg_sizeof_float()              mulle_vararg_sizeof_fp( float)
#define mulle_vararg_sizeof_double()             mulle_vararg_sizeof_fp( double)


/* Only promote to int what C promotes to int (types smaller than int).
 * Larger types are stored as themselves, which avoids a value changing
 * signedness/representation on the way in and keeps writer and reader in
 * agreement. This is also warning free for large constants.
 */
#define mulle_vararg_push_integer( ap, type, value)    \
do                                                     \
{                                                      \
   if( sizeof( type) < sizeof( int))                   \
      _mulle_vararg_push( ap, int, (int) (value));     \
   else                                                \
      _mulle_vararg_push( ap, type, (value));          \
}                                                      \
while( 0)


#define mulle_vararg_push_fp( ap, type, value)         \
do                                                     \
{                                                      \
   if( sizeof( type) <= sizeof( double))               \
      _mulle_vararg_push( ap, double, (value));        \
   else                                                \
      _mulle_vararg_push( ap, long double, (value));   \
}                                                      \
while( 0)


#define mulle_vararg_push_struct( ap, value)           \
do                                                     \
{                                                      \
   ap.p = mulle_pointer_align( ap.p, alignof( value)); \
   memcpy( ap.p, &value, sizeof( value));              \
   ap.p = &((char *) ap.p)[ sizeof( value)];           \
}                                                      \
while( 0)

#define mulle_vararg_push_union( ap, value) \
   mulle_vararg_push_struct( ap, value)


#define mulle_vararg_push_pointer( ap, value) \
   _mulle_vararg_push( ap, void *, value)

#define mulle_vararg_push_functionpointer( ap, value)        \
do                                                           \
{                                                            \
   void (*functionpointer)( void);                           \
   functionpointer = (void (*)( void)) (value);              \
   ap.p = mulle_pointer_align( ap.p, alignof( void (*)( void))); \
   memcpy( ap.p, &functionpointer, sizeof( functionpointer));\
   ap.p = &((char *) ap.p)[ sizeof( functionpointer)];       \
}                                                            \
while( 0)


#define mulle_vararg_push_char( ap, value)  \
   mulle_vararg_push_integer( ap, char, value)

#define mulle_vararg_push_short( ap, value)  \
   mulle_vararg_push_integer( ap, short, value)

#define mulle_vararg_push_int( ap, value)  \
   mulle_vararg_push_integer( ap, int, value)

#define mulle_vararg_push_int32( ap, value)  \
   mulle_vararg_push_integer( ap, int32_t, value)

#define mulle_vararg_push_int64( ap, value)  \
   mulle_vararg_push_integer( ap, int64_t, value)

#define mulle_vararg_push_long( ap, value)  \
   mulle_vararg_push_integer( ap, long, value)

#define mulle_vararg_push_longlong( ap, value)  \
   mulle_vararg_push_integer( ap, long long, value)


#define mulle_vararg_push_unsignedchar( ap, value) \
   mulle_vararg_push_integer( ap, unsigned char, value)

#define mulle_vararg_push_unsignedshort( ap, value) \
   mulle_vararg_push_integer( ap, unsigned short, value)


#define mulle_vararg_push_unsignedint( ap, value) \
   mulle_vararg_push_integer( ap, unsigned int, value)

#define mulle_vararg_push_uint32( ap, value)  \
   mulle_vararg_push_integer( ap, uint32_t, value)

#define mulle_vararg_push_uint64( ap, value)  \
   mulle_vararg_push_integer( ap, uint64_t, value)

#define mulle_vararg_push_unsignedlong( ap, value) \
   mulle_vararg_push_integer( ap, unsigned long, value)

#define mulle_vararg_push_unsignedlonglong( ap, value) \
   mulle_vararg_push_integer( ap, unsigned long long, value)


#define mulle_vararg_push_float( ap, value) \
   mulle_vararg_push_fp( ap, float, value)

#define mulle_vararg_push_double( ap, value) \
   mulle_vararg_push_fp( ap, double, value)

#define mulle_vararg_push_longdouble( ap, value) \
   mulle_vararg_push_fp( ap, long double, value)


#define mulle_vararg_builder_do( name, size) \
   mulle_alloca_do( name, mulle_vararg_builderbuffer_t, mulle_vararg_builderbuffer_n( size))


#endif
