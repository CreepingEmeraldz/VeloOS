# WAMR's call into a native function on 64-bit Windows (Microsoft's calling convention): rcx the function, rdx the
# arguments as wasm_runtime_invoke_native lays them out there (4 floating-point registers, 4 integer ones, then those for
# the stack), r8 how many are for the stack.
    .text
    .globl invokeNative
invokeNative:
    push %rbp
    mov %rsp, %rbp
    mov %rcx, %r11
    mov %rdx, %rax
    mov %r8, %r10
    mov %r8, %rcx            # an odd number of them: 8 bytes more, so the stack stays 16-byte aligned
    and $1, %rcx
    shl $3, %rcx
    sub %rcx, %rsp
1:  test %r10, %r10
    je 2f
    push 56(%rax,%r10,8)     # the last one first: args[8 + r10 - 1]
    dec %r10
    jmp 1b
2:  movsd 0(%rax), %xmm0
    movsd 8(%rax), %xmm1
    movsd 16(%rax), %xmm2
    movsd 24(%rax), %xmm3
    mov 32(%rax), %rcx
    mov 40(%rax), %rdx
    mov 48(%rax), %r8
    mov 56(%rax), %r9
    sub $32, %rsp            # the callee's home space
    call *%r11
    leave
    ret
