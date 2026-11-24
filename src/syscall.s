/* syscall.s - call a kernel API function with six cdecl arguments.
 *
 * The syscall dispatcher always has six words to forward (the ABI uses at
 * most six).  Extra arguments are harmless in cdecl: the callee simply
 * ignores them and we clean the stack ourselves.
 */

.section .text

.global _sys_call6
_sys_call6:
    pushl %ebp
    movl  %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi

    movl 8(%ebp), %eax          /* fn   */
    movl 12(%ebp), %ecx         /* args: args[0] at 0(%ecx) */

    pushl 20(%ecx)              /* arg6 = args[5] */
    pushl 16(%ecx)              /* arg5 = args[4] */
    pushl 12(%ecx)              /* arg4 = args[3] */
    pushl 8(%ecx)               /* arg3 = args[2] */
    pushl 4(%ecx)               /* arg2 = args[1] */
    pushl 0(%ecx)               /* arg1 = args[0] */
    call  *%eax
    addl  $24, %esp

    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    ret


/* Same, but for the modern CDE control calls that take up to eight cdecl
 * arguments (window, x, y, w, h, label, checked/tag...).  The extra slots
 * are harmless for the older six-argument API entries. */
.global _sys_call8
_sys_call8:
    pushl %ebp
    movl  %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi

    movl 8(%ebp), %eax          /* fn   */
    movl 12(%ebp), %ecx         /* args */

    pushl 28(%ecx)              /* arg8 */
    pushl 24(%ecx)              /* arg7 */
    pushl 20(%ecx)              /* arg6 */
    pushl 16(%ecx)              /* arg5 */
    pushl 12(%ecx)              /* arg4 */
    pushl 8(%ecx)               /* arg3 */
    pushl 4(%ecx)               /* arg2 */
    pushl 0(%ecx)               /* arg1 */
    call  *%eax
    addl  $32, %esp

    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    ret
