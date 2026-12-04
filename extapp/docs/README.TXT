CatOS Application Development
=============================

A CatOS program ("CE app") is a flat 32-bit x86 binary whose entry point
is ce_main().  The kernel loads it at 16 MiB, zeroes its bss and fills in
the API table before calling ce_main(argc, argv).

Everything below works both on a host machine and, for the first two
steps, inside CatOS itself.


1. WRITE
--------
Start from TEMPLATE.C in this directory:

    #include "ce_api_decl.h"     /* declares the 186-entry API table */

    int ce_main(int argc, char **argv) {
        catos_api_t *api = CE_API();
        api->write("hello from CatOS\n");
        return 0;
    }

See API.TXT for every call.  The ones you will reach for first:

    write / putc / cls           console output
    cat / save / file_exists     read and write files
    gfx_text / gfx_fill_rect     draw, if you call cde_enter()
    cde_win_create / cde_win_*   windows and widgets
    exec / fork / fd_*           processes and pipes
    sock_* / net_*               TCP and UDP
    drv_register / drv_outb      write a device driver


2. BUILD ON A HOST  (recommended)
---------------------------------
From the repository root:

    sh extapp/build_ce.sh myapp.c          -> extapp/bin/myapp.ce

The script detects a freestanding i386 toolchain, links to a PE image with
extapp/ce.ld, converts it to a flat binary and wraps the CE01 header.  The
program kind (console vs GUI) is taken from the source: if it calls
cde_enter( the header marks it as GUI.


3. BUILD INSIDE CATOS  (no host machine)
-----------------------------------------
CatOS ships a C compiler, an assembler and a linker:

    run /bin/gcc.ce gcc myapp.c myapp.asm     C  -> assembly
    run /bin/nasm.ce myapp.asm myapp.obj      assembly -> object
    run /bin/ld.ce myapp.obj myapp.exe        link

The one step that still needs a host is wrapping the .ce header
(build/mkce.py).  Until that runs in-system, copy myapp.exe back to a host
and wrap it there, or run the whole build on the host.


4. RUN
------
    run myapp                console program, runs in the terminal
    spawn /bin/myapp.ce      same, but does not block the shell

To put it on the desktop:

    deskadd MyApp /bin/myapp.ce 5
    (then start the desktop again; kind 5 = generic app icon)


5. READ MORE
------------
    API.TXT        every call, with its signature
    CEFORMAT.TXT   the .ce file format and header layout
