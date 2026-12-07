# atomic_ops.s - read-modify-write forms on memory, as titles have them
#
# Written by hand so each case pins one instruction form, not what the
# compiler would pick. Every routine is cdecl:
#   uint32_t op(volatile void *word, uint32_t count, uint32_t arg)
# and returns the number of times a thread's own bit was found wrong (the
# bit cases) or 0. Lost updates in the count cases show in the total.

# No exception handlers here: mark the object SafeSEH-compatible, which
# nxdk's link (/safeseh) requires of every object.
        .def    @feat.00
        .scl    3
        .type   0
        .endef
        .globl  @feat.00
        .set    @feat.00, 1

        .intel_syntax noprefix
        .text

# Shared prologue and epilogue: edx = word, ecx = count, eax = arg,
# edi = misses.
.macro ENTER name
        .globl  _\name
        .p2align 4
_\name:
        push    ebx
        push    esi
        push    edi
        mov     edx, [esp + 16]
        mov     ecx, [esp + 20]
        mov     eax, [esp + 24]
        xor     edi, edi
.endm

.macro LEAVE
        mov     eax, edi
        pop     edi
        pop     esi
        pop     ebx
        ret
.endm

# --- counts: one instruction per round, the total says if any was lost ---

.macro COUNT name, insn:vararg
        ENTER   \name
1:      \insn
        dec     ecx
        jnz     1b
        LEAVE
.endm

        COUNT   op_inc,      inc dword ptr [edx]
        COUNT   op_dec,      dec dword ptr [edx]
        COUNT   op_add,      add dword ptr [edx], 3
        COUNT   op_sub,      sub dword ptr [edx], 3
        COUNT   op_lock_inc, lock inc dword ptr [edx]
        COUNT   op_lock_dec, lock dec dword ptr [edx]
        COUNT   op_lock_add, lock add dword ptr [edx], 3
        COUNT   op_lock_sub, lock sub dword ptr [edx], 3

# xadd adds and returns the old value: ebx = 1 each round.
        ENTER   op_xadd
1:      mov     ebx, 1
        xadd    dword ptr [edx], ebx
        dec     ecx
        jnz     1b
        LEAVE

        ENTER   op_lock_xadd
1:      mov     ebx, 1
        lock xadd dword ptr [edx], ebx
        dec     ecx
        jnz     1b
        LEAVE

# Increment by compare-and-swap, retrying on a miss.
.macro CAS_INC name, prefix:vararg
        ENTER   \name
        mov     esi, ecx
1:      mov     eax, [edx]
2:      lea     ebx, [eax + 1]
        \prefix cmpxchg dword ptr [edx], ebx
        jnz     2b
        dec     esi
        jnz     1b
        LEAVE
.endm

        CAS_INC op_cmpxchg
        CAS_INC op_lock_cmpxchg, lock

# 64-bit increment by cmpxchg8b; the carry into the high word is exercised
# when the caller starts the low word near its top.
        ENTER   op_lock_cmpxchg8b
        mov     esi, ecx            # esi = count, edi = word: cmpxchg8b
        mov     edi, edx            # takes edx:eax and ecx:ebx
1:      mov     eax, [edi]
        mov     edx, [edi + 4]
2:      mov     ebx, eax
        mov     ecx, edx
        add     ebx, 1
        adc     ecx, 0
        lock cmpxchg8b qword ptr [edi]
        jnz     2b
        dec     esi
        jnz     1b
        xor     edi, edi
        LEAVE

# --- own bits: each thread sets and clears its own bit (eax = mask or bit
# number) and checks after each step that the word shows what it wrote ---

.macro OR_AND name, prefix:vararg
        ENTER   \name
        mov     esi, eax
        not     esi
1:      \prefix or dword ptr [edx], eax
        test    dword ptr [edx], eax
        jnz     2f
        inc     edi
2:      \prefix and dword ptr [edx], esi
        test    dword ptr [edx], eax
        jz      3f
        inc     edi
3:      dec     ecx
        jnz     1b
        LEAVE
.endm

        OR_AND  op_or_and
        OR_AND  op_lock_or_and, lock

.macro XOR2 name, prefix:vararg
        ENTER   \name
1:      \prefix xor dword ptr [edx], eax
        test    dword ptr [edx], eax
        jnz     2f
        inc     edi
2:      \prefix xor dword ptr [edx], eax
        test    dword ptr [edx], eax
        jz      3f
        inc     edi
3:      dec     ecx
        jnz     1b
        LEAVE
.endm

        XOR2    op_xor
        XOR2    op_lock_xor, lock

# bts/btr report the old bit in CF: it must be clear before the set and set
# before the reset.
.macro BTS_BTR name, prefix:vararg
        ENTER   \name
1:      \prefix bts dword ptr [edx], eax
        jnc     2f
        inc     edi
2:      \prefix btr dword ptr [edx], eax
        jc      3f
        inc     edi
3:      dec     ecx
        jnz     1b
        LEAVE
.endm

        BTS_BTR op_bts_btr
        BTS_BTR op_lock_bts_btr, lock

# --- a spin lock on xchg around two plain increments: word points at
# { lock, a, b }; inside, a and b must be equal ---

        ENTER   op_xchg_lock
1:      mov     ebx, 1
2:      xchg    dword ptr [edx], ebx
        test    ebx, ebx
        jz      3f
        mov     ebx, 1
        jmp     2b
3:      mov     ebx, [edx + 4]
        cmp     ebx, [edx + 8]
        je      4f
        inc     edi
4:      inc     ebx
        mov     [edx + 4], ebx
        mov     ebx, [edx + 8]
        inc     ebx
        mov     [edx + 8], ebx
        mov     dword ptr [edx], 0
        dec     ecx
        jnz     1b
        LEAVE
