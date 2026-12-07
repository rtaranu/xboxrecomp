"""lock xadd / lock cmpxchg are InterlockedIncrement and friends.

Both used to fall through to a TODO comment: a reference count that never
moved and a compare-and-swap that never swapped. That was harmless while every
guest thread ran synchronously, and stopped being harmless once the runtime
began spawning real host threads for a title's workers.

Lowering them to a plain read-modify-write would not do either: a racing
sequence is the exact bug these instructions exist to prevent.
"""
import unittest

from .disasm import BasicBlock, Instruction, Operand
from .lifter import Lifter, lift_basic_block


def _mem_ecx():
    return Operand(type="mem", mem_base="ecx", mem_index=None, mem_scale=1,
                   mem_disp=0, mem_size=4)


def _lift(mnemonic, src_reg="eax"):
    insn = Instruction(0, 3, mnemonic, "dword ptr [ecx], %s" % src_reg, "0fc101")
    insn.operands = [_mem_ecx(), Operand(type="reg", reg=src_reg)]
    lifted, _ = lift_basic_block(
        Lifter(), BasicBlock(start=0, instructions=[insn]))
    return chr(10).join(lifted)


class AtomicLiftTest(unittest.TestCase):
    def test_xadd_is_atomic_and_returns_the_old_value(self):
        generated = _lift("xadd", "edx")
        self.assertIn("RECOMP_ATOMIC_ADD32", generated)
        self.assertIn("_old", generated)
        self.assertNotIn("TODO", generated)

    def test_cmpxchg_is_a_real_compare_and_swap(self):
        generated = _lift("cmpxchg", "edx")
        self.assertIn("RECOMP_ATOMIC_CAS32", generated)
        # eax is only replaced when the comparand did not match.
        self.assertIn("if (_old != _cmp) eax = _old;", generated)
        self.assertNotIn("TODO", generated)

    def test_cmpxchg_snapshots_the_flags_before_touching_eax(self):
        # The ZF a following jz reads must come from the compare cmpxchg did,
        # not from eax after it may have been overwritten.
        generated = _lift("cmpxchg", "edx")
        cmp_at = generated.index("_fa = _old; _fb = _cmp;")
        eax_at = generated.index("if (_old != _cmp) eax = _old;")
        self.assertLess(cmp_at, eax_at)

    def test_lock_prefixed_forms_lift_the_same_way(self):
        for m in ("lock xadd", "lock cmpxchg"):
            with self.subTest(mnemonic=m):
                generated = _lift(m, "edx")
                self.assertNotIn("TODO", generated)
                self.assertIn("RECOMP_ATOMIC_", generated)


def _imm(v):
    return Operand(type="imm", imm=v)


def _lift_ops(mnemonic, operands, lock=False):
    insn = Instruction(0, 3, mnemonic, "", "", lock=lock)
    insn.operands = operands
    lifted, _ = lift_basic_block(
        Lifter(), BasicBlock(start=0, instructions=[insn]))
    return chr(10).join(lifted)


class XchgMemoryTest(unittest.TestCase):
    """xchg with a memory operand locks the bus without a prefix: it is the
    exchange a title's spinlocks are built on, so it lifts to one atomic
    exchange, not a load and a store another thread can get between."""

    def test_either_operand_order_is_one_exchange(self):
        for ops in ([_mem_ecx(), Operand(type="reg", reg="eax")],
                    [Operand(type="reg", reg="eax"), _mem_ecx()]):
            generated = _lift_ops("xchg", ops)
            self.assertIn("RECOMP_ATOMIC_XCHG32(XBOX_PTR(ecx), eax)", generated)
            self.assertIn("eax = _old;", generated)
            self.assertNotIn("MEM32", generated)

    def test_narrow_exchanges_keep_their_width(self):
        mem = _mem_ecx()
        mem.mem_size = 1
        generated = _lift_ops("xchg", [mem, Operand(type="reg", reg="dl")])
        self.assertIn("RECOMP_ATOMIC_XCHG8(XBOX_PTR(ecx), LO8(edx))", generated)
        self.assertIn("SET_LO8(edx, _old)", generated)

    def test_two_registers_stay_a_plain_swap(self):
        generated = _lift_ops("xchg", [Operand(type="reg", reg="eax"),
                                       Operand(type="reg", reg="edx")])
        self.assertNotIn("RECOMP_ATOMIC", generated)


class LockedReadModifyWriteTest(unittest.TestCase):
    """lock inc/dec/add/or/... used to be unimplemented sites. Each lifts as
    the bare instruction on a local copy inside a compare-and-swap loop."""

    def test_each_form_is_a_compare_and_swap_loop(self):
        cases = {"inc": [], "dec": [], "neg": [], "not": [],
                 "add": [Operand(type="reg", reg="eax")],
                 "sub": [_imm(1)], "and": [_imm(0xF0)], "or": [_imm(2)],
                 "xor": [Operand(type="reg", reg="edx")], "bts": [_imm(3)]}
        for m, rest in cases.items():
            with self.subTest(mnemonic=m):
                generated = _lift_ops(m, [_mem_ecx()] + rest, lock=True)
                self.assertIn("_lk_old = MEM32(ecx); _lk_v = _lk_old;", generated)
                self.assertIn("RECOMP_ATOMIC_CAS32(XBOX_PTR(ecx), _lk_old,"
                              " _lk_v) != _lk_old", generated)
                self.assertNotIn("RECOMP_UNIMPL", generated)
                # The memory operand is read once and written by the swap only.
                self.assertEqual(generated.count("MEM32"), 1)

    def test_the_prefix_in_the_mnemonic_lifts_the_same(self):
        self.assertEqual(
            _lift_ops("lock inc", [_mem_ecx()]),
            _lift_ops("inc", [_mem_ecx()], lock=True))

    def test_the_flags_come_from_the_local_copy(self):
        generated = _lift_ops("dec", [_mem_ecx()], lock=True)
        self.assertIn("_fa = (uint32_t)(_lk_v)", generated)

    def test_without_the_prefix_the_lift_is_unchanged(self):
        self.assertNotIn("RECOMP_ATOMIC", _lift_ops("inc", [_mem_ecx()]))

    def test_what_is_not_lifted_is_still_reported(self):
        narrow = _mem_ecx()
        narrow.mem_size = 2
        generated = _lift_ops("inc", [narrow], lock=True)
        self.assertIn('RECOMP_UNIMPL("lock', generated)


class LockedBitStringTest(unittest.TestCase):
    """lock bts/btr/btc with the bit in a register address a bit string: the
    dword is base + (offset >> 5) * 4, picked once, and the swap loop works on
    it with the offset modulo 32."""

    def test_the_dword_is_picked_by_the_offset(self):
        for m in ("bts", "btr", "btc"):
            with self.subTest(mnemonic=m):
                generated = _lift_ops(
                    m, [_mem_ecx(), Operand(type="reg", reg="eax")], lock=True)
                self.assertNotIn("RECOMP_UNIMPL", generated)
                self.assertIn("uint32_t _lk_a = (ecx) + (((int32_t)(eax) >> 5) * 4);",
                              generated)
                self.assertIn("_lk_old = MEM32(_lk_a);", generated)
                self.assertIn("RECOMP_ATOMIC_CAS32(XBOX_PTR(_lk_a), _lk_old,"
                              " _lk_v) != _lk_old", generated)
                self.assertIn("(eax & 31)", generated)
                self.assertEqual(generated.count("MEM32"), 1)

    def test_the_carry_is_the_bit_before_the_write(self):
        insns = []
        for m, ops in (("bts", [_mem_ecx(), Operand(type="reg", reg="eax")]),
                       ("jb", [_imm(0x100)])):
            insn = Instruction(len(insns) * 4, 4, m, "", "", lock=(m == "bts"))
            insn.operands = ops
            insns.append(insn)
        lifter = Lifter()
        lifter.needs_cf = True
        lifted, _ = lift_basic_block(lifter, BasicBlock(start=0, instructions=insns))
        generated = chr(10).join(lifted)
        loop = generated.index("do {")
        snap = generated.index("_cf = (int)((_lk_v >> (eax & 31)) & 1u);")
        write = generated.index("_lk_v = (_lk_v | (1u << (eax & 31)))")
        self.assertLess(loop, snap)
        self.assertLess(snap, write)

    def test_an_immediate_bit_keeps_the_plain_loop(self):
        generated = _lift_ops("bts", [_mem_ecx(), _imm(3)], lock=True)
        self.assertNotIn("_lk_a", generated)
        self.assertIn("_lk_old = MEM32(ecx);", generated)


def _mem_esi_q():
    return Operand(type="mem", mem_base="esi", mem_index=None, mem_scale=1,
                   mem_disp=0, mem_size=8)


class Cmpxchg8bTest(unittest.TestCase):
    """cmpxchg8b was an unimplemented site with or without the prefix: the
    64-bit compare-and-swap lock-free lists and 64-bit counters are made of
    never happened."""

    def test_it_is_one_64_bit_compare_and_swap(self):
        for lock in (True, False):
            with self.subTest(lock=lock):
                generated = _lift_ops("cmpxchg8b", [_mem_esi_q()], lock=lock)
                self.assertNotIn("RECOMP_UNIMPL", generated)
                self.assertIn("uint64_t _cmp8 = ((uint64_t)edx << 32) | eax;",
                              generated)
                self.assertIn("RECOMP_ATOMIC_CAS64(XBOX_PTR(esi), _cmp8,"
                              " ((uint64_t)ecx << 32) | ebx)", generated)
                self.assertIn("if (_old8 != _cmp8) { eax = (uint32_t)_old8;"
                              " edx = (uint32_t)(_old8 >> 32); }", generated)

    def test_je_reads_the_snapshot(self):
        insns = []
        for m, ops in (("cmpxchg8b", [_mem_esi_q()]), ("jne", [_imm(0x100)])):
            insn = Instruction(len(insns) * 4, 4, m, "", "", lock=(m != "jne"))
            insn.operands = ops
            insns.append(insn)
        lifted, _ = lift_basic_block(Lifter(), BasicBlock(start=0, instructions=insns))
        generated = chr(10).join(lifted)
        self.assertIn("_fa = (uint32_t)(_old8 != _cmp8); _fb = 0;", generated)
        tail = generated.split("cmpxchg8b */")[-1]
        self.assertIn("_fa", tail)
        self.assertNotIn("_flags", tail)


class InterruptFlagTest(unittest.TestCase):
    """cli and sti were unimplemented sites; they bracket the code a title
    wants no interrupt routine to run beside."""

    def test_cli_and_sti_call_the_runtime(self):
        self.assertIn("xbox_GuestInterruptsOff();", _lift_ops("cli", []))
        self.assertIn("xbox_GuestInterruptsOn();", _lift_ops("sti", []))
