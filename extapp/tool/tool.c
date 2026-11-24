/* tool/tool.c - unified in-guest CatOS toolchain entry.
 *
 * One .ce hosts three sub-tools, selected by argv[1]:
 *
 *   tool.ce nasm <in.asm> <out.o>     -- assembler (x86 subset)
 *   tool.ce gcc  <in.c>   <out.s>     -- C-subset compiler
 *   tool.ce ld  <a.o [b.o..]> <out.ce> -- linker (last arg = output)
 *
 * The shell exposes them as nasm / gcc / ld; the same .ce is also
 * packaged under those three names for direct `run` access.
 */
#include "../ce_abi.h"
#include "obj.h"
#include "common.c"

#ifndef HOST_TEST
__attribute__((section(".ce_api")))
catos_api_t *__ce_api = (catos_api_t *)0;
#endif

int tool_asm(const char *in, const char *out);
int tool_nasm(const char *in, const char *out);
int tool_cc(const char *in, const char *out);
int tool_ld(int argc, char **argv);

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    if (argc < 2) {
        api()->write("usage: tool <nasm|gcc|ld> ...\n");
        return 1;
    }
    const char *cmd = argv[1];

    /* Explicit sub-command form:  tool.ce gcc <in> <out>  (`run /bin/gcc.ce gcc ...`) */
    if (t_strcmp(cmd, "nasm") == 0) {
        if (argc < 4) { api()->write("usage: nasm <in.asm> <out.o>\n"); return 1; }
        return tool_nasm(argv[2], argv[3]) < 0 ? 1 : 0;
    }
    if (t_strcmp(cmd, "asm") == 0) {
        /* one-step assemble+link straight to a .ce (matches host asm) */
        if (argc < 4) { api()->write("usage: asm <in.asm> <out.ce>\n"); return 1; }
        return tool_asm(argv[2], argv[3]) < 0 ? 1 : 0;
    }
    if (t_strcmp(cmd, "gcc") == 0 || t_strcmp(cmd, "cc") == 0) {
        if (argc < 4) { api()->write("usage: gcc <in.c> <out.s>\n"); return 1; }
        return tool_cc(argv[2], argv[3]) < 0 ? 1 : 0;
    }
    if (t_strcmp(cmd, "ld") == 0) {
        if (argc < 4) { api()->write("usage: ld <a.o ...> <out.ce>\n"); return 1; }
        /* tool_ld expects argv[1..argc-2] = inputs, argv[argc-1] = output;
         * here the inputs start at argv[2], so shift one slot. */
        return tool_ld(argc - 1, argv + 1) < 0 ? 1 : 0;
    }

    /* Shortcut form: the shell launches the per-tool copy directly, e.g.
     * argv = ["/bin/gcc.ce", "1.c", "1.asm"] with NO sub-command layer.
     * Infer the tool from argv[0]'s base name and shift the arguments. */
    const char *base = argv[0];
    const char *slash = base;
    for (const char *q = base; *q; q++) if (*q == '/' || *q == '\\') slash = q + 1;
    base = slash;
    char name[16];
    int ni = 0;
    while (base[ni] && ni < 15 && base[ni] != '.') { name[ni] = base[ni]; ni++; }
    name[ni] = 0;

    if (t_strcmp(name, "gcc") == 0 || t_strcmp(name, "cc") == 0) {
        if (argc < 3) { api()->write("usage: gcc <in.c> <out.s>\n"); return 1; }
        return tool_cc(argv[1], argv[2]) < 0 ? 1 : 0;
    }
    if (t_strcmp(name, "nasm") == 0 || t_strcmp(name, "asm") == 0) {
        if (argc < 3) { api()->write("usage: nasm <in.asm> <out.o>\n"); return 1; }
        return tool_nasm(argv[1], argv[2]) < 0 ? 1 : 0;
    }
    if (t_strcmp(name, "ld") == 0) {
        if (argc < 3) { api()->write("usage: ld <a.o ...> <out.ce>\n"); return 1; }
        /* tool_ld keeps an argv[0] placeholder: argv[0]=program path,
         * inputs = argv[1..argc-2], output = argv[argc-1]; do not shift. */
        return tool_ld(argc, argv) < 0 ? 1 : 0;
    }

    api()->write("tool: unknown command ");
    api()->write(cmd);
    api()->write("\n");
    return 1;
}
