/*
 * webdbg_hook_rv.S: gancho de bloco (-fsanitize-coverage=trace-pc) no RISC-V (ESP32-C3).
 *
 * O caminho comum (nada ligado) sao 4 instrucoes. Com algo ligado, guarda s0..s11 de quem chamou (os
 * registradores que sobrevivem a chamadas, onde o compilador deixa as variaveis locais) e chama a
 * parte em C com: endereco do bloco (ra), ponteiro de pilha de quem chamou e os registradores salvos.
 * No Xtensa o gancho e em C (webdbg_breaks.c): os registradores saem da pilha depois do "spill".
 */
#if defined(__riscv)
    .section .iram1.webdbg_hook, "ax"
    .global __sanitizer_cov_trace_pc
    .type   __sanitizer_cov_trace_pc, @function
    .align  2
__sanitizer_cov_trace_pc:
    lui     t0, %hi(webdbg_hot)
    lw      t0, %lo(webdbg_hot)(t0)
    bnez    t0, 1f
    ret
1:
    addi    sp, sp, -64
    sw      ra, 60(sp)
    sw      s0, 0(sp)
    sw      s1, 4(sp)
    sw      s2, 8(sp)
    sw      s3, 12(sp)
    sw      s4, 16(sp)
    sw      s5, 20(sp)
    sw      s6, 24(sp)
    sw      s7, 28(sp)
    sw      s8, 32(sp)
    sw      s9, 36(sp)
    sw      s10, 40(sp)
    sw      s11, 44(sp)
    mv      a0, ra              /* endereco do bloco (retorno para quem chamou) */
    addi    a1, sp, 64          /* ponteiro de pilha de quem chamou */
    mv      a2, sp              /* s0..s11 de quem chamou */
    call    webdbg_trace_pc_slow
    lw      ra, 60(sp)
    addi    sp, sp, 64
    ret
    .size   __sanitizer_cov_trace_pc, . - __sanitizer_cov_trace_pc
#endif
