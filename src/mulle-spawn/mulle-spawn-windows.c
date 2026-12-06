/*
 *  mulle-spawn-windows.c
 *  mulle-spawn
 *
 *  Copyright (c) 2026 Nat! - Mulle kybernetiK.
 *  All rights reserved.
 *
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  Redistributions of source code must retain the above copyright notice, this
 *  list of conditions and the following disclaimer.
 *
 *  Redistributions in binary form must reproduce the above copyright notice,
 *  this list of conditions and the following disclaimer in the documentation
 *  and/or other materials provided with the distribution.
 *
 *  Neither the name of Mulle kybernetiK nor the names of its contributors
 *  may be used to endorse or promote products derived from this software
 *  without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 *  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 *  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 *  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 *  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 *  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 *  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 *  POSSIBILITY OF SUCH DAMAGE.
 */
#ifdef _WIN32

#include "mulle-spawn.h"
#include "include-private.h"

#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/*
 * ConPTY (Windows 10 1809) is not in every SDK this library is built against --
 * the mingw headers used for the cross build here predate it, and _WIN32_WINNT
 * may be set low elsewhere. The feature is resolved from `kernel32` at runtime
 * anyway (so an older system is a refusal and not a load failure), which means
 * the compiler only needs the *names*. So they are supplied here when the SDK
 * does not, rather than forcing a minimum SDK on every caller.
 *
 * The function pointers used to call them are declared in the launch code; here
 * only the types and constants are filled in. Nothing is linked: every one of
 * these is reached through GetProcAddress.
 */
#if ! defined( HPCON)
typedef HANDLE   HPCON;
#endif
#if ! defined( PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE)
/*
 * ProcThreadAttributePseudoConsole is 22; the attribute value is it OR'd with
 * PROC_THREAD_ATTRIBUTE_INPUT (0x00020000), giving 0x00020016. The number is
 * what the kernel matches on -- an earlier 0x0002000B here was attribute 11 and
 * was rejected as "Unhandled attribute", which is how this was found.
 */
# define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE   ((DWORD) 0x00020016)
#endif
#if ! defined( EXTENDED_STARTUPINFO_PRESENT)
# define EXTENDED_STARTUPINFO_PRESENT          ((DWORD) 0x00080000)
#endif


#define MULLE_SPAWN_CHUNK   4096


/*
 * The command line, assembled a wchar at a time. It is built in UTF-16 because
 * that is what CreateProcessW takes; quoting a converted copy afterwards would
 * mean quoting two encodings instead of one.
 */
struct mulle_spawn_wbuffer
{
   wchar_t                  *bytes;
   size_t                   length;
   size_t                   capacity;
   struct mulle_allocator   *allocator;
};


static int   mulle_spawn_wbuffer_append( struct mulle_spawn_wbuffer *p,
                                         const wchar_t *s,
                                         size_t length)
{
   wchar_t   *q;
   size_t    size;

   if( p->length + length + 1 > p->capacity)
   {
      size = p->capacity ? p->capacity * 2 : 256;
      while( size < p->length + length + 1)
         size *= 2;

      q = mulle_allocator_realloc( p->allocator, p->bytes,
                                   size * sizeof( wchar_t));
      if( ! q)
         return( -1);

      p->bytes    = q;
      p->capacity = size;
   }

   memcpy( p->bytes + p->length, s, length * sizeof( wchar_t));
   p->length           += length;
   p->bytes[ p->length] = 0;
   return( 0);
}


static int   mulle_spawn_wbuffer_append_char( struct mulle_spawn_wbuffer *p,
                                              wchar_t c)
{
   return( mulle_spawn_wbuffer_append( p, &c, 1));
}


/*
 * Appends one argument, quoted so the C runtime in the child hands back
 * exactly these bytes. These are the rules the runtime documents (and that
 * CommandLineToArgvW implements): a backslash is literal unless a double quote
 * follows it, in which case backslashes double -- and one extra backslash
 * makes the quote itself literal.
 */
static int   mulle_spawn_wbuffer_append_argument( struct mulle_spawn_wbuffer *p,
                                                  const wchar_t *arg)
{
   size_t   backslashes;
   size_t   i;
   int      quoted;

   quoted = ( ! *arg) || (wcspbrk( arg, L" \t\n\v\"") != NULL);
   if( quoted)
   {
      if( mulle_spawn_wbuffer_append_char( p, L'"'))
         return( -1);
   }

   for(;;)
   {
      backslashes = 0;
      while( *arg == L'\\')
      {
         arg++;
         backslashes++;
      }

      if( ! *arg)
      {
         /* trailing backslashes precede the closing quote, so they double */
         if( quoted)
            backslashes *= 2;
         for( i = 0; i < backslashes; i++)
         {
            if( mulle_spawn_wbuffer_append_char( p, L'\\'))
               return( -1);
         }
         if( ! quoted)
            return( 0);
         return( mulle_spawn_wbuffer_append_char( p, L'"'));
      }

      /* a quote is escaped by the backslashes before it, and needs one more */
      if( *arg == L'"')
         backslashes = backslashes * 2 + 1;

      for( i = 0; i < backslashes; i++)
      {
         if( mulle_spawn_wbuffer_append_char( p, L'\\'))
            return( -1);
      }
      if( mulle_spawn_wbuffer_append_char( p, *arg))
         return( -1);
      arg++;
   }
}


/*
 * mulle-spawn speaks UTF-8, Windows speaks UTF-16. Converting at the boundary
 * keeps a non-ASCII path or argument from being mangled by the active code
 * page -- which is also why a consumer of a spawned child wants the UTF-8
 * application manifest, or the child will mangle it right back.
 */
static wchar_t   *mulle_spawn_utf8_to_utf16( struct mulle_allocator *allocator,
                                             const char *s)
{
   wchar_t   *result;
   int       size;

   if( ! s)
      return( NULL);

   size = MultiByteToWideChar( CP_UTF8, 0, s, -1, NULL, 0);
   if( size <= 0)
      return( NULL);

   result = mulle_allocator_malloc( allocator, (size_t) size * sizeof( wchar_t));
   if( ! result)
      return( NULL);

   if( ! MultiByteToWideChar( CP_UTF8, 0, s, -1, result, size))
   {
      mulle_allocator_free( allocator, result);
      return( NULL);
   }
   return( result);
}


static char   *mulle_spawn_utf16_to_utf8( struct mulle_allocator *allocator,
                                          const wchar_t *s)
{
   char   *result;
   int    size;

   if( ! s)
      return( NULL);

   size = WideCharToMultiByte( CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
   if( size <= 0)
      return( NULL);

   result = mulle_allocator_malloc( allocator, (size_t) size);
   if( ! result)
      return( NULL);

   if( ! WideCharToMultiByte( CP_UTF8, 0, s, -1, result, size, NULL, NULL))
   {
      mulle_allocator_free( allocator, result);
      return( NULL);
   }
   return( result);
}


/*
 * A child inherits a handle only if the handle was made inheritable, and the
 * standard handles we were given are not ours to re-flag. Duplicating them
 * yields an inheritable copy whichever way they were created.
 *
 * `did_duplicate` tells the caller whether it owns the result and has to close
 * it -- closing the parent's own stdin or stderr would be a nasty surprise.
 */
static HANDLE   mulle_spawn_inheritable_handle( DWORD std, int *did_duplicate)
{
   HANDLE   handle;
   HANDLE   result;

   *did_duplicate = 0;

   handle = GetStdHandle( std);
   if( ! handle || handle == INVALID_HANDLE_VALUE)
      return( INVALID_HANDLE_VALUE);

   if( DuplicateHandle( GetCurrentProcess(), handle,
                        GetCurrentProcess(), &result,
                        0, TRUE, DUPLICATE_SAME_ACCESS))
   {
      *did_duplicate = 1;
      return( result);
   }

   /* nothing to duplicate: use it as it is and hope it is inheritable */
   return( handle);
}


/*
 * The command line CreateProcessW wants, and the application name beside it.
 * They are two allocations rather than one because the caller frees them at
 * different moments: the application name has to outlive the call, the command
 * line is handed over to CreateProcessW.
 */
struct mulle_spawn_command
{
   wchar_t                  *application;
   wchar_t                  *commandline;
   struct mulle_allocator   *allocator;
};


static int   mulle_spawn_command_init( struct mulle_spawn_command *p,
                                       char * const *argv,
                                       struct mulle_allocator *allocator)
{
   struct mulle_spawn_wbuffer   wbuf;
   wchar_t                      **wargv;
   int                          failed;
   int                          i;
   int                          nargs;

   p->application = NULL;
   p->commandline = NULL;
   p->allocator   = allocator;

   wbuf.bytes     = NULL;
   wbuf.length    = 0;
   wbuf.capacity  = 0;
   wbuf.allocator = allocator;

   for( nargs = 0; argv[ nargs]; nargs++)
      ;

   wargv = mulle_allocator_malloc( allocator,
                                   (size_t) (nargs + 1) * sizeof( wchar_t *));
   if( ! wargv)
      return( -1);

   /* zeroed, so the cleanup path can free a half built array */
   memset( wargv, 0, (size_t) (nargs + 1) * sizeof( wchar_t *));
   failed = 1;

   for( i = 0; i < nargs; i++)
   {
      wargv[ i] = mulle_spawn_utf8_to_utf16( allocator, argv[ i]);
      if( ! wargv[ i])
         goto done;
   }

   /*
    * The child parses this itself, and its argv[ 0] is the first token here --
    * not necessarily the application name we hand CreateProcessW.
    */
   for( i = 0; i < nargs; i++)
   {
      if( i)
      {
         if( mulle_spawn_wbuffer_append_char( &wbuf, L' '))
            goto done;
      }
      if( mulle_spawn_wbuffer_append_argument( &wbuf, wargv[ i]))
         goto done;
   }

   p->application = wargv[ 0];
   p->commandline = wbuf.bytes;

   wargv[ 0]  = NULL;      /* now the command's, not the scratch array's */
   wbuf.bytes = NULL;
   failed     = 0;

done:
   for( i = 0; i < nargs; i++)
   {
      if( wargv[ i])
         mulle_allocator_free( allocator, wargv[ i]);
   }
   mulle_allocator_free( allocator, wargv);

   if( wbuf.bytes)
      mulle_allocator_free( allocator, wbuf.bytes);

   return( failed ? -1 : 0);
}


static void   mulle_spawn_command_done( struct mulle_spawn_command *p)
{
   if( p->application)
      mulle_allocator_free( p->allocator, p->application);
   if( p->commandline)
      mulle_allocator_free( p->allocator, p->commandline);

   p->application = NULL;
   p->commandline = NULL;
}


/*
 * Whether `argv[ 0]` names a place or a program to be looked for.
 *
 * This is the difference between the two halves of the contract in the
 * header: an absolute path is used as it is, and a bare name is resolved the
 * way the C library would resolve it. Windows has one API for both and the
 * caller picks between them by passing `lpApplicationName` or not:
 *
 *   `lpApplicationName` given -- the name is completed with the current drive
 *   and directory, and nothing else. `PATH` is not consulted.
 *   `lpApplicationName` NULL -- the first token of the command line is the
 *   program, and it is looked for along the same road a shell would take,
 *   `PATH` included.
 *
 * So a bare name has to go the second way, or `execvp` semantics stop being
 * true on this platform alone. "c:name" counts as a place already: it is a
 * drive relative path, not something to search for.
 */
static int   mulle_spawn_is_bare_name( const wchar_t *s)
{
   if( ! s || ! *s)
      return( 0);

   if( wcschr( s, L'\\') || wcschr( s, L'/'))
      return( 0);

   if( s[ 1] == L':')
      return( 0);

   return( 1);
}


/*
 * The environment block CreateProcessW wants: the `NAME=VALUE` strings as
 * UTF-16, each with its own terminator, and one more to end the block. It is
 * the one thing in here that is not a string.
 *
 * The caller's order is kept. Windows documents the block as sorted
 * alphabetically, and has never required it -- the child walks it, and the
 * block NSTask builds is built the same way.
 *
 * `capacity` is measured first and then filled, so a failure to convert costs
 * a NULL rather than a half written block. The count includes the extra
 * terminator, which is why the arithmetic below is exactly in bounds.
 */
static wchar_t   *mulle_spawn_environment_block( struct mulle_allocator *allocator,
                                                 char * const *env)
{
   size_t    offset;
   size_t    capacity;
   wchar_t   *block;
   int       count;
   int       i;
   int       n;

   capacity = 2;                 /* the two terminators, which an empty block is */
   for( count = 0; env[ count]; count++)
      capacity += (size_t) MultiByteToWideChar( CP_UTF8, 0, env[ count], -1, NULL, 0);

   block = mulle_allocator_malloc( allocator, capacity * sizeof( wchar_t));
   if( ! block)
      return( NULL);

   offset = 0;
   for( i = 0; i < count; i++)
   {
      n = MultiByteToWideChar( CP_UTF8, 0, env[ i], -1,
                               &block[ offset], (int) (capacity - offset));
      if( ! n)
      {
         mulle_allocator_free( allocator, block);
         return( NULL);
      }
      offset += (size_t) n;
   }

   block[ offset]     = 0;
   block[ offset + 1] = 0;
   return( block);
}



int   mulle_spawn_get_executable_path( char *buf, size_t length)
{
   char      *utf8;
   wchar_t   wide[ 4096];
   size_t    len;
   size_t    wide_size;
   DWORD     size;

   if( ! buf || ! length)
      return( -1);

   wide_size = sizeof( wide) / sizeof( wide[ 0]);
   size      = GetModuleFileNameW( NULL, wide, (DWORD) wide_size);
   if( ! size || size == (DWORD) wide_size)
      return( -1);

   utf8 = mulle_spawn_utf16_to_utf8( NULL, wide);
   if( ! utf8)
      return( -1);

   len = strlen( utf8);
   if( len + 1 > length)
   {
      mulle_allocator_free( NULL, utf8);
      return( -1);
   }

   memcpy( buf, utf8, len + 1);
   mulle_allocator_free( NULL, utf8);
   return( (int) len);
}

/*
 * -------------------------------------------------------------------- handles
 *
 * The same CreateProcess, minus the loop that reads until the child is gone:
 * the caller has the descriptors now, and does its own reading.
 */
struct mulle_spawn_platform
{
   HANDLE   process;
   HANDLE   thread;
   DWORD    exit_code;
   int      reaped;

   /* created with CREATE_NEW_PROCESS_GROUP, which is what interrupt needs */
   int      own_group;

   /*
    * The pseudoconsole, when `options.conpty` asked for one. `conpty` is the
    * HPCON; the two pipes are the child's side of the io channel and are held
    * only until the process is created (ConPTY takes its own copies then). The
    * handle's `in` and `out` are the *master* end of that same channel. It is
    * captured as a `void *` because HPCON is `HANDLE` and this struct predates
    * it -- a cast at each use keeps the type honest without a typedef war.
    */
   void     *conpty;
   HANDLE   conpty_in;
   HANDLE   conpty_out;

   /*
    * Somebody asked for this child to end (`terminate` or `close`), which the
    * platform cannot say afterwards: `TerminateProcess` leaves an exit code of
    * 1 behind, and "terminated" would then be indistinguishable from a child
    * that exited 1. NSTask has been reporting exactly that for as long as it
    * has had a Windows port. So it is remembered instead of guessed.
    */
   int      terminated;
};


#define MULLE_SPAWN_PROCESS(h)   ((struct mulle_spawn_platform *) (h)->platform)


/*
 * Turns a pipe end into a descriptor, which is what a caller wants if it is to
 * speak the same protocol on this platform as on the other one. The descriptor
 * owns the handle from here on -- and `_open_osfhandle` only takes it when it
 * succeeds, so a failure still has to close it.
 */
static int   mulle_spawn_take_fd( HANDLE *p_handle, int flags)
{
   intptr_t   fd;

   fd = _open_osfhandle( (intptr_t) *p_handle, flags);
   if( fd == -1)
   {
      CloseHandle( *p_handle);
      *p_handle = INVALID_HANDLE_VALUE;
      return( -1);
   }

   *p_handle = INVALID_HANDLE_VALUE;
   return( (int) fd);
}


/*
 * A descriptor the caller already holds, made inheritable for the child.
 *
 * The kernel handle behind a CRT descriptor is not ours and need not be
 * inheritable, and CreateProcessW can only pass on what the child is allowed to
 * inherit -- so it is duplicated as inheritable. The duplicate is this call's
 * to close once the child has it; the caller's descriptor is untouched, which
 * is the point of the mode.
 *
 * `_get_osfhandle` is the question, and it is the same one POSIX asks with
 * `fcntl`: a descriptor that is not open comes back INVALID_HANDLE_VALUE with
 * `errno` as EBADF. A CRT descriptor with no kernel handle behind it answers
 * the same way, which is the right answer -- there would be nothing to pass on.
 */
static HANDLE   mulle_spawn_inheritable_descriptor( int fd)
{
   HANDLE     handle;
   HANDLE     duplicate;
   intptr_t   value;

   if( fd < 0)
   {
      errno = EBADF;
      return( INVALID_HANDLE_VALUE);
   }

   value = _get_osfhandle( fd);
   if( value == (intptr_t) -1)
      return( INVALID_HANDLE_VALUE);

   handle = (HANDLE) value;

   if( ! DuplicateHandle( GetCurrentProcess(), handle,
                          GetCurrentProcess(), &duplicate,
                          0, TRUE, DUPLICATE_SAME_ACCESS))
      return( INVALID_HANDLE_VALUE);

   return( duplicate);
}


static HANDLE   mulle_spawn_null_handle( DWORD access)
{
   SECURITY_ATTRIBUTES   sa;

   sa.nLength              = sizeof( sa);
   sa.lpSecurityDescriptor = NULL;
   sa.bInheritHandle       = TRUE;

   return( CreateFileW( L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        &sa, OPEN_EXISTING, 0, NULL));
}


static void   mulle_spawn_record_fate( DWORD exit_code,
                                       int killed,
                                       struct mulle_spawn_result *p)
{
   if( ! p)
      return;

   p->exit_code     = 0;
   p->signal_number = 0;   /* there are no signals here, whatever it did */

   if( killed)
   {
      p->status = mulle_spawn_terminated;
      return;
   }

   /*
    * A child that died of a fault arrives as a non zero exit code in the top
    * half of the range -- there is no signal_number to put it in and the enum
    * has no "crashed", so the code is reported as the platform gives it.
    */
   p->status    = mulle_spawn_exited;
   p->exit_code = (int) exit_code;
}


/*
 * ConPTY, resolved lazily and by name.
 *
 * `CreatePseudoConsole` and friends live in `kernel32` but only from Windows 10
 * 1809 on. Linking against them directly would make the whole library refuse to
 * load on anything older -- which is a worse failure than the feature being
 * unavailable -- so they are looked up the first time somebody asks, exactly as
 * `NtSuspendProcess` is below. The first failure is cached: a system that does
 * not have ConPTY does not grow it later in the same process.
 */
typedef HRESULT (WINAPI *MulleSpawnCreatePseudoConsole)( COORD, HANDLE, HANDLE,
                                                         DWORD, HPCON *);
typedef VOID (WINAPI *MulleSpawnClosePseudoConsole)( HPCON);
typedef HRESULT (WINAPI *MulleSpawnResizePseudoConsole)( HPCON, COORD);


static int   mulle_spawn_conpty_resolve( MulleSpawnCreatePseudoConsole *p_create,
                                         MulleSpawnClosePseudoConsole *p_close,
                                         MulleSpawnResizePseudoConsole *p_resize)
{
   HMODULE   kernel32;

   kernel32 = GetModuleHandleW( L"kernel32.dll");
   if( ! kernel32)
      return( -1);

   *p_create = (MulleSpawnCreatePseudoConsole) (void *)
               GetProcAddress( kernel32, "CreatePseudoConsole");
   *p_close  = (MulleSpawnClosePseudoConsole) (void *)
               GetProcAddress( kernel32, "ClosePseudoConsole");
   *p_resize = (MulleSpawnResizePseudoConsole) (void *)
               GetProcAddress( kernel32, "ResizePseudoConsole");

   if( ! *p_create || ! *p_close || ! *p_resize)
   {
      *p_create = NULL;
      *p_close  = NULL;
      *p_resize = NULL;
      return( -1);
   }
   return( 0);
}


/*
 * Starts `argv` on a pseudoconsole the library makes, and hands back its master
 * side. This is the Windows half of the terminal story -- the child runs on a
 * console that only exists as two pipes here, which is exactly what a terminal
 * emulator wants: bytes in, bytes out, and a program that believes it is on a
 * terminal in between.
 *
 * The shape is forced by ConPTY itself. `CreatePseudoConsole` takes the
 * child's side of the io pipes and, once the process is created with the
 * `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` attribute, keeps its own copies -- so
 * the child's ends are closed here right after `CreateProcessW`. The parent is
 * left with the other ends of the same two pipes, which are read and written as
 * one channel: `h->in` and `h->out` are the same descriptor, opened read/write
 * on the write end (ConPTY multiplexes both directions over this pair), and
 * `h->err` is -1 because the terminal carries stderr with stdout.
 *
 * The standard STARTUPINFO handles are left alone: a ConPTY child gets its
 * stdio from the console it was given, not from STARTF_USESTDHANDLES.
 */
static int   mulle_spawn_open_conpty( struct mulle_spawn_handle *h,
                                      char * const *argv,
                                      struct mulle_spawn_options const *options)
{
   struct mulle_spawn_command        command;
   struct mulle_spawn_platform       *platform;
   MulleSpawnCreatePseudoConsole     create;
   MulleSpawnClosePseudoConsole      close_console;
   MulleSpawnResizePseudoConsole     resize;
   PROCESS_INFORMATION               pi = { 0 };
   STARTUPINFOEXW                    si = { 0 };
   COORD                             size;
   wchar_t                           *directory   = NULL;
   wchar_t                           *environment = NULL;
   HANDLE                            in_read     = INVALID_HANDLE_VALUE;
   HANDLE                            in_write    = INVALID_HANDLE_VALUE;
   HANDLE                            out_read    = INVALID_HANDLE_VALUE;
   HANDLE                            out_write   = INVALID_HANDLE_VALUE;
   HPCON                             hpc        = NULL;
   DWORD                             creation_flags;
   SIZE_T                            attribute_size;
   int                               rval;

   MULLE_C_ASSERT( sizeof( struct mulle_spawn_platform) <= sizeof( h->platform));

   if( mulle_spawn_conpty_resolve( &create, &close_console, &resize))
   {
      errno = ENOTSUP;
      return( -1);
   }

   memset( h, 0, sizeof( *h));
   h->in  = -1;
   h->out = -1;
   h->err = -1;

   platform              = MULLE_SPAWN_PROCESS( h);
   platform->process     = NULL;
   platform->thread      = NULL;
   platform->reaped      = 0;
   platform->own_group   = 0;
   platform->terminated  = 0;
   platform->conpty      = NULL;
   platform->conpty_in   = INVALID_HANDLE_VALUE;
   platform->conpty_out  = INVALID_HANDLE_VALUE;

   command.application = NULL;
   command.commandline = NULL;

   rval = -1;

   /*
    * The failure mode this call reports is "no pseudoconsole was made", whatever
    * the step that failed -- the pipes, the console, the process. `CreatePipe`
    * and `CreateProcessW` leave `errno` alone, and a caller testing for ENOTSUP
    * would otherwise read a stale value, so it is set once here and the specific
    * paths only override it where they have something better to say.
    */
   errno = ENOTSUP;

   /*
    * Two pipes, not one: the console reads the child's input from one end and
    * writes its output to another. The ends handed to `CreatePseudoConsole` are
    * the console's (in_read, out_write); the ends this process keeps are the
    * other two -- in_write to type into the terminal, out_read to watch it. A
    * pseudoconsole is bidirectional in effect but not in mechanism, so the
    * master is two descriptors and not one.
    */
   if( ! CreatePipe( &in_read, &in_write, NULL, 0))
      goto done;
   if( ! CreatePipe( &out_read, &out_write, NULL, 0))
      goto done;

   if( mulle_spawn_command_init( &command, argv, NULL))
      goto done;

   size.X = (options->conpty_columns > 0) ? (SHORT) options->conpty_columns : 80;
   size.Y = (options->conpty_rows > 0) ? (SHORT) options->conpty_rows : 24;

   if( FAILED( create( size, in_read, out_write, 0, &hpc)))
   {
      errno = ENOTSUP;
      goto done;
   }

   if( options->env)
   {
      environment = mulle_spawn_environment_block( NULL, options->env);
      if( ! environment)
         goto done;
   }

   if( options->directory)
   {
      directory = mulle_spawn_utf8_to_utf16( NULL, options->directory);
      if( ! directory)
         goto done;
   }

   /*
    * The pseudoconsole attribute is what makes the child a terminal child. Only
    * the attribute list is different from the ordinary launch; everything else
    * -- the environment block, the directory, the flags -- is the same.
    *
    * The list is two calls: the first, with no list, only reports how much room
    * it needs; the second fills it. That is the documented dance and the only
    * way to size it on a system whose heap layout we do not know.
    */
   si.StartupInfo.cb = sizeof( si);

   attribute_size = 0;
   (void) InitializeProcThreadAttributeList( NULL, 1, 0, &attribute_size);
   if( ! attribute_size)
      goto done;

   si.lpAttributeList = HeapAlloc( GetProcessHeap(), 0, attribute_size);
   if( ! si.lpAttributeList)
      goto done;

   if( ! InitializeProcThreadAttributeList( si.lpAttributeList, 1, 0,
                                            &attribute_size))
      goto done;

   if( ! UpdateProcThreadAttribute( si.lpAttributeList, 0,
                                    PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                    hpc, sizeof( hpc), NULL, NULL))
      goto done;

   creation_flags = EXTENDED_STARTUPINFO_PRESENT;
   if( options->new_process_group)
      creation_flags |= CREATE_NEW_PROCESS_GROUP;
   if( environment)
      creation_flags |= CREATE_UNICODE_ENVIRONMENT;

   if( ! CreateProcessW( mulle_spawn_is_bare_name( command.application)
                            ? NULL
                            : command.application,
                         command.commandline,
                         NULL, NULL, TRUE,
                         creation_flags, (LPVOID) environment, directory,
                         &si.StartupInfo, &pi))
      goto done;

   /*
    * The console holds its own copies of the ends it was given now, so these
    * can go -- and must, or the caller's `out_read` would never see EOF when
    * the child exits. What is left are the host's ends: in_write and out_read.
    */
   CloseHandle( in_read);
   in_read  = INVALID_HANDLE_VALUE;
   CloseHandle( out_write);
   out_write = INVALID_HANDLE_VALUE;

   platform = MULLE_SPAWN_PROCESS( h);
   platform->process    = pi.hProcess;
   platform->thread     = pi.hThread;
   platform->own_group  = options->new_process_group ? 1 : 0;
   platform->conpty     = hpc;
   platform->conpty_in  = INVALID_HANDLE_VALUE;
   platform->conpty_out = INVALID_HANDLE_VALUE;
   pi.hProcess          = NULL;
   pi.hThread           = NULL;
   hpc                  = NULL;

   /*
    * What the caller holds: write into the terminal on `in`, read from it on
    * `out`. They are two different descriptors because a pseudoconsole is two
    * pipes underneath, even though a terminal looks like one channel. `err` is
    * -1: the terminal carries stderr with stdout, there is no third stream.
    */
   platform->conpty_in = in_write;
   in_write            = INVALID_HANDLE_VALUE;
   h->in = mulle_spawn_take_fd( &platform->conpty_in, _O_WRONLY | _O_BINARY | _O_NOINHERIT);
   if( h->in < 0)
      goto done;

   platform->conpty_out = out_read;
   out_read             = INVALID_HANDLE_VALUE;
   h->out = mulle_spawn_take_fd( &platform->conpty_out, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
   if( h->out < 0)
      goto done;

   h->err    = -1;
   h->pid    = (unsigned long) GetProcessId( platform->process);
   h->opened = 1;
   rval      = 0;

done:
   if( si.lpAttributeList)
   {
      DeleteProcThreadAttributeList( si.lpAttributeList);
      HeapFree( GetProcessHeap(), 0, si.lpAttributeList);
   }

   if( in_read != INVALID_HANDLE_VALUE)
      CloseHandle( in_read);
   if( in_write != INVALID_HANDLE_VALUE)
      CloseHandle( in_write);
   if( out_read != INVALID_HANDLE_VALUE)
      CloseHandle( out_read);
   if( out_write != INVALID_HANDLE_VALUE)
      CloseHandle( out_write);

   if( hpc)
      close_console( hpc);

   if( directory)
      mulle_allocator_free( NULL, directory);
   if( environment)
      mulle_allocator_free( NULL, environment);

   mulle_spawn_command_done( &command);

   if( rval)
   {
      if( platform->thread)
         CloseHandle( platform->thread);
      if( platform->process)
         CloseHandle( platform->process);
      if( h->in >= 0)
         _close( h->in);
      if( h->out >= 0)
         _close( h->out);
      h->in  = -1;
      h->out = -1;
      h->err = -1;
      h->pid = 0;
   }
   return( rval);
}


int   mulle_spawn_open_with_options( struct mulle_spawn_handle *h,
                                     char * const *argv,
                                     struct mulle_spawn_options const *options)
{
   /* a zeroed one is the default: inherited environment, inherited streams */
   static struct mulle_spawn_options const   default_options;


   struct mulle_spawn_command    command;
   struct mulle_spawn_platform   *platform;
   PROCESS_INFORMATION           pi    = { 0 };
   SECURITY_ATTRIBUTES           sa    = { 0 };
   STARTUPINFOW                  si    = { 0 };
   DWORD                         creation_flags = 0;
   wchar_t                       *directory   = NULL;
   wchar_t                       *environment = NULL;
   HANDLE                        child_err  = INVALID_HANDLE_VALUE;
   HANDLE                        child_in   = INVALID_HANDLE_VALUE;
   HANDLE                        child_out  = INVALID_HANDLE_VALUE;
   HANDLE                        parent_err = INVALID_HANDLE_VALUE;
   HANDLE                        parent_in  = INVALID_HANDLE_VALUE;
   HANDLE                        parent_out = INVALID_HANDLE_VALUE;
   int                           created;
   int                           own_err;
   int                           own_in;
   int                           own_out;
   int                           rval;

   MULLE_C_ASSERT( sizeof( struct mulle_spawn_platform) <= sizeof( h->platform));

   if( ! h || ! argv || ! argv[ 0])
      return( -1);

   if( ! options)
      options = &default_options;

   /*
    * A pseudoconsole is a different launch altogether -- the child's stdio is
    * the console, not the pipe and descriptor plumbing below -- so it is its
    * own function rather than a branch in this one.
    */
   if( options->conpty)
      return( mulle_spawn_open_conpty( h, argv, options));

   memset( h, 0, sizeof( *h));
   h->in  = -1;
   h->out = -1;
   h->err = -1;

   platform              = MULLE_SPAWN_PROCESS( h);
   platform->process     = NULL;
   platform->thread      = NULL;
   platform->reaped      = 0;
   platform->own_group   = 0;
   platform->terminated  = 0;

   command.application = NULL;
   command.commandline = NULL;

   created = 0;
   own_err = 0;
   own_in  = 0;
   own_out = 0;
   rval    = -1;

   sa.nLength              = sizeof( sa);
   sa.lpSecurityDescriptor = NULL;
   sa.bInheritHandle       = TRUE;

   if( mulle_spawn_command_init( &command, argv, NULL))
      return( -1);

   /*
    * For each of the three streams: what the child gets, and what we keep.
    * INHERIT duplicates, because our own standard handles are not ours to
    * re-flag as inheritable; DISCARD is the null device; PIPE gives the parent
    * the end it needs and leaves only the child's end inheritable.
    */
   switch( options->in_mode)
   {
   case MULLE_SPAWN_PIPE :
      if( ! CreatePipe( &child_in, &parent_in, &sa, 0))
         goto done;
      (void) SetHandleInformation( parent_in, HANDLE_FLAG_INHERIT, 0);
      break;

   case MULLE_SPAWN_DISCARD :
      child_in = mulle_spawn_null_handle( GENERIC_READ);
      break;

   case MULLE_SPAWN_DESCRIPTOR :
      /* the duplicate is ours, so `own_in` says the child's end is closed */
      child_in = mulle_spawn_inheritable_descriptor( options->in_descriptor);
      own_in   = 1;
      break;

   default :
      child_in = mulle_spawn_inheritable_handle( STD_INPUT_HANDLE, &own_in);
      break;
   }

   /* an inherited stream may legitimately be absent; a made one may not */
   if( child_in == INVALID_HANDLE_VALUE && options->in_mode != MULLE_SPAWN_INHERIT)
      goto done;

   switch( options->out_mode)
   {
   case MULLE_SPAWN_PIPE :
      if( ! CreatePipe( &parent_out, &child_out, &sa, 0))
         goto done;
      (void) SetHandleInformation( parent_out, HANDLE_FLAG_INHERIT, 0);
      break;

   case MULLE_SPAWN_DISCARD :
      child_out = mulle_spawn_null_handle( GENERIC_WRITE);
      break;

   case MULLE_SPAWN_DESCRIPTOR :
      child_out = mulle_spawn_inheritable_descriptor( options->out_descriptor);
      own_out   = 1;
      break;

   default :
      child_out = mulle_spawn_inheritable_handle( STD_OUTPUT_HANDLE, &own_out);
      break;
   }

   if( child_out == INVALID_HANDLE_VALUE && options->out_mode != MULLE_SPAWN_INHERIT)
      goto done;

   switch( options->err_mode)
   {
   case MULLE_SPAWN_PIPE :
      if( ! CreatePipe( &parent_err, &child_err, &sa, 0))
         goto done;
      (void) SetHandleInformation( parent_err, HANDLE_FLAG_INHERIT, 0);
      break;

   case MULLE_SPAWN_DISCARD :
      child_err = mulle_spawn_null_handle( GENERIC_WRITE);
      break;

   case MULLE_SPAWN_DESCRIPTOR :
      child_err = mulle_spawn_inheritable_descriptor( options->err_descriptor);
      own_err   = 1;
      break;

   default :
      child_err = mulle_spawn_inheritable_handle( STD_ERROR_HANDLE, &own_err);
      break;
   }

   if( child_err == INVALID_HANDLE_VALUE && options->err_mode != MULLE_SPAWN_INHERIT)
      goto done;

   si.cb         = sizeof( si);
   si.dwFlags    = STARTF_USESTDHANDLES;
   si.hStdInput  = child_in;
   si.hStdOutput = child_out;
   si.hStdError  = child_err;

   /*
    * NULL is CreateProcessW's "the same environment as the parent", which is
    * what an absent `env` means -- so a block is only built when there is one
    * to build.
    */
   if( options->env)
   {
      environment = mulle_spawn_environment_block( NULL, options->env);
      if( ! environment)
         goto done;
   }

   /*
    * No check of our own here, unlike POSIX: CreateProcessW refuses an
    * `lpCurrentDirectory` that is not a directory, which is the failure the
    * caller asked for. NULL is its "the directory this process is in".
    */
   if( options->directory)
   {
      directory = mulle_spawn_utf8_to_utf16( NULL, options->directory);
      if( ! directory)
         goto done;
   }

   /*
    * CREATE_NO_WINDOW, because a child of this library is not something to put
    * a window on the screen -- and, when the caller asked for it, a process
    * group of its own, which is the only way `interrupt` can be aimed.
    *
    * CREATE_UNICODE_ENVIRONMENT, because the block that was just built is
    * UTF-16 and CreateProcessW reads it as ANSI without the flag. The two are
    * not optional together: an environment that is handed over without it is
    * decoded into garbage rather than refused, so the child comes up with the
    * parent's variables gone and its own missing -- which reads exactly like
    * "this platform does not support a replaced environment".
    */
   creation_flags = CREATE_NO_WINDOW;
   if( options->new_process_group)
      creation_flags |= CREATE_NEW_PROCESS_GROUP;
   if( environment)
      creation_flags |= CREATE_UNICODE_ENVIRONMENT;

   if( ! CreateProcessW( mulle_spawn_is_bare_name( command.application)
                            ? NULL
                            : command.application,
                         command.commandline,
                         NULL, NULL, TRUE,
                         creation_flags, (LPVOID) environment, directory,
                         &si, &pi))
      goto done;

   created = 1;

   if( parent_in != INVALID_HANDLE_VALUE)
   {
      h->in = mulle_spawn_take_fd( &parent_in, _O_WRONLY | _O_BINARY | _O_NOINHERIT);
      if( h->in < 0)
         goto done;
   }

   if( parent_out != INVALID_HANDLE_VALUE)
   {
      h->out = mulle_spawn_take_fd( &parent_out, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
      if( h->out < 0)
         goto done;
   }

   if( parent_err != INVALID_HANDLE_VALUE)
   {
      h->err = mulle_spawn_take_fd( &parent_err, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
      if( h->err < 0)
         goto done;
   }

   platform->process   = pi.hProcess;
   platform->thread    = pi.hThread;
   platform->own_group = options->new_process_group ? 1 : 0;
   pi.hProcess         = NULL;
   pi.hThread          = NULL;

   h->pid    = (unsigned long) GetProcessId( platform->process);
   h->opened = 1;
   rval      = 0;

done:
   /* the child's ends are not the parent's to keep, started or not */
   if( child_in != INVALID_HANDLE_VALUE && (own_in || options->in_mode != MULLE_SPAWN_INHERIT))
      CloseHandle( child_in);
   if( child_out != INVALID_HANDLE_VALUE && (own_out || options->out_mode != MULLE_SPAWN_INHERIT))
      CloseHandle( child_out);
   if( child_err != INVALID_HANDLE_VALUE && (own_err || options->err_mode != MULLE_SPAWN_INHERIT))
      CloseHandle( child_err);

   /*
    * A handle that cannot be handed over whole is not worth handing over: a
    * child nobody holds the descriptors for is a leak with extra steps, so it
    * goes down with the attempt.
    */
   if( created && rval)
   {
      (void) TerminateProcess( pi.hProcess, 1);
      (void) WaitForSingleObject( pi.hProcess, INFINITE);
   }

   if( pi.hThread)
      CloseHandle( pi.hThread);
   if( pi.hProcess)
      CloseHandle( pi.hProcess);

   if( rval)
   {
      if( parent_in != INVALID_HANDLE_VALUE)
         CloseHandle( parent_in);
      if( parent_out != INVALID_HANDLE_VALUE)
         CloseHandle( parent_out);
      if( parent_err != INVALID_HANDLE_VALUE)
         CloseHandle( parent_err);

      if( h->in >= 0)
         _close( h->in);
      if( h->out >= 0)
         _close( h->out);
      if( h->err >= 0)
         _close( h->err);

      h->in  = -1;
      h->out = -1;
      h->err = -1;
   }

   if( directory)
      mulle_allocator_free( NULL, directory);
   if( environment)
      mulle_allocator_free( NULL, environment);

   mulle_spawn_command_done( &command);
   return( rval);
}


int   mulle_spawn_wait( struct mulle_spawn_handle *h,
                        mulle_relativetime_t timeout,
                        struct mulle_spawn_result *p)
{
   struct mulle_spawn_platform   *platform;
   DWORD                         exit_code;
   DWORD                         milliseconds;
   DWORD                         waited;

   if( ! h || ! h->opened)
      return( -1);

   platform = MULLE_SPAWN_PROCESS( h);
   if( platform->reaped)
   {
      mulle_spawn_record_fate( platform->exit_code, 0, p);
      return( 1);
   }

   milliseconds = (timeout < 0.0) ? INFINITE : (DWORD) (timeout * 1000.0);

   waited = WaitForSingleObject( platform->process, milliseconds);
   if( waited == WAIT_TIMEOUT)
      return( 0);
   if( waited != WAIT_OBJECT_0)
      return( -1);

   exit_code = 0;
   if( ! GetExitCodeProcess( platform->process, &exit_code))
      return( -1);

   platform->exit_code = exit_code;
   platform->reaped    = 1;
   h->opened           = 0;
   h->pid              = 0;

   mulle_spawn_record_fate( exit_code, platform->terminated, p);
   return( 1);
}


int   mulle_spawn_terminate( struct mulle_spawn_handle *h)
{
   struct mulle_spawn_platform   *platform;

   if( ! h || ! h->opened)
      return( -1);

   platform = MULLE_SPAWN_PROCESS( h);
   if( platform->reaped || ! platform->process)
      return( 0);

   /* there is no SIGTERM to send, so this is as abrupt as the platform gets */
   if( ! TerminateProcess( platform->process, 1))
      return( -1);

   /* so that the wait that follows does not have to call this an exit */
   platform->terminated = 1;
   return( 0);
}


/*
 * `NtSuspendProcess` and `NtResumeProcess` are in `ntdll`, and they are what
 * the platform actually offers for this: the documented API has no way to stop
 * a running process except to end it. The Foundation has resolved them the same
 * lazy way for as long as it has had a Windows `NSTask`; here the resolution
 * failing is a real answer rather than a crash, so it is reported as ENOTSUP.
 */
typedef LONG (NTAPI *MulleSpawnNtProcessProc)( HANDLE);


static MulleSpawnNtProcessProc   mulle_spawn_nt_process_proc( const char *name)
{
   HMODULE   ntdll;

   ntdll = GetModuleHandleW( L"ntdll.dll");
   if( ! ntdll)
      return( NULL);

   return( (MulleSpawnNtProcessProc) (void *) GetProcAddress( ntdll, name));
}


static int   mulle_spawn_nt_process_call( struct mulle_spawn_handle *h,
                                          const char *name)
{
   struct mulle_spawn_platform   *platform;
   MulleSpawnNtProcessProc       proc;

   if( ! h || ! h->opened)
      return( -1);

   platform = MULLE_SPAWN_PROCESS( h);
   if( platform->reaped || ! platform->process)
      return( 0);

   proc = mulle_spawn_nt_process_proc( name);
   if( ! proc)
   {
      errno = ENOTSUP;
      return( -1);
   }

   if( proc( platform->process) < 0)
      return( -1);

   return( 0);
}


int   mulle_spawn_suspend( struct mulle_spawn_handle *h)
{
   return( mulle_spawn_nt_process_call( h, "NtSuspendProcess"));
}


int   mulle_spawn_resume( struct mulle_spawn_handle *h)
{
   return( mulle_spawn_nt_process_call( h, "NtResumeProcess"));
}


/*
 * Ctrl+Break, aimed at the child's own group.
 *
 * IT IS NOT CTRL_C_EVENT, and that is the point: Ctrl+C cannot be sent to a
 * group other than the caller's own, so the only way to interrupt a child
 * without interrupting everything else on this console is Ctrl+Break plus a
 * child that was created with a group of its own. Without
 * `options.new_process_group` there is no such group to aim at, and this
 * refuses -- which is the honest answer, and what the old "interrupt means
 * terminate" was standing in for.
 */
int   mulle_spawn_interrupt( struct mulle_spawn_handle *h)
{
   struct mulle_spawn_platform   *platform;

   if( ! h || ! h->opened)
      return( -1);

   platform = MULLE_SPAWN_PROCESS( h);
   if( platform->reaped || ! platform->process)
      return( 0);

   if( ! platform->own_group)
   {
      errno = ENOTSUP;
      return( -1);
   }

   if( ! GenerateConsoleCtrlEvent( CTRL_BREAK_EVENT, (DWORD) h->pid))
      return( -1);

   return( 0);
}


/*
 * Releases the pseudoconsole, if this handle has one. `ClosePseudoConsole`
 * tears down the console and, because ConPTY holds the child's ends of the io
 * pipe, that is what makes the caller's read see EOF -- so it has to happen
 * before the master descriptor is closed, not after. Resolved by name for the
 * same reason the launch is: the symbol may not exist on this system, and a
 * handle only has a `conpty` on a system where it did.
 */
static void   mulle_spawn_release_conpty( struct mulle_spawn_platform *platform)
{
   MulleSpawnCreatePseudoConsole   create;
   MulleSpawnClosePseudoConsole    close_console;
   MulleSpawnResizePseudoConsole   resize;

   if( ! platform->conpty)
      return;

   if( ! mulle_spawn_conpty_resolve( &create, &close_console, &resize))
      close_console( (HPCON) platform->conpty);

   platform->conpty = NULL;
}


int   mulle_spawn_close( struct mulle_spawn_handle *h,
                         struct mulle_spawn_result *p)
{
   struct mulle_spawn_platform   *platform;
   DWORD                         exit_code;
   int                           killed;

   if( ! h)
      return( -1);

   platform = MULLE_SPAWN_PROCESS( h);
   killed   = 0;

   /*
    * Only a handle that was opened has a platform to look at. One that was
    * merely initialized closes its descriptors, of which it has none, and
    * nothing else -- that is the whole reason handle_init exists.
    */
   if( h->opened)
   {
      if( ! platform->reaped && platform->process)
      {
         /*
          * A child that has not come back is not an error to report, it is a
          * process to end. TerminateProcess is unconditional, which is exactly
          * what close needs.
          */
         (void) TerminateProcess( platform->process, 1);
         killed = 1;
         (void) WaitForSingleObject( platform->process, INFINITE);

         exit_code = 0;
         if( GetExitCodeProcess( platform->process, &exit_code))
         {
            platform->exit_code = exit_code;
            platform->reaped    = 1;
         }
      }

      if( p && platform->reaped)
         mulle_spawn_record_fate( platform->exit_code, killed, p);

      if( platform->thread)
         CloseHandle( platform->thread);
      if( platform->process)
         CloseHandle( platform->process);

      /* before the master descriptor goes, or the caller's read never sees EOF */
      mulle_spawn_release_conpty( platform);
   }

   if( h->in >= 0)
      _close( h->in);
   if( h->out >= 0 && h->out != h->in)
      _close( h->out);
   if( h->err >= 0)
      _close( h->err);

   memset( h, 0, sizeof( *h));
   h->in  = -1;
   h->out = -1;
   h->err = -1;
   return( 0);
}


/*
 * The opposite of close: the child is not terminated and not waited for, only
 * let go -- and here that means closing the two kernel handles this backend was
 * holding for it. With the last handle closed the process keeps running and its
 * exit code is never collected by anybody, which is what detaching gives up.
 */
int   mulle_spawn_detach( struct mulle_spawn_handle *h)
{
   struct mulle_spawn_platform   *platform;

   if( ! h)
      return( -1);

   platform = MULLE_SPAWN_PROCESS( h);

   if( h->opened)
   {
      if( platform->thread)
         CloseHandle( platform->thread);
      if( platform->process)
         CloseHandle( platform->process);

      /*
       * A detached pseudoconsole is torn down with the rest: its master is not
       * the caller's to keep, and leaving the console alive would keep the
       * child attached to a terminal nobody holds. The child runs on regardless,
       * which is what detach promises.
       */
      mulle_spawn_release_conpty( platform);
   }

   if( h->in >= 0)
      _close( h->in);
   if( h->out >= 0 && h->out != h->in)
      _close( h->out);
   if( h->err >= 0)
      _close( h->err);

   memset( h, 0, sizeof( *h));
   h->in  = -1;
   h->out = -1;
   h->err = -1;
   return( 0);
}

#endif // _WIN32
