import os
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'game'))
import machine_code  # noqa: E402

CODE = """
    .globl f
    .type f, @function
f:  push %r13
    sub $0x20, %rsp
    test %edi, %edi
    je 1f
    lea 0x10(%rbx), %r13
    {store}
    jmp 2f
1:  cmp $5, %esi
    {other}
2:  mov 0x8(%rsp), %r13
3:  or (%rcx), %rax
    mov %rax, 0x0(%r13)
    add $0x20, %rsp
    pop %r13
    ret
4:  lea 0x18(%rbx), %r13
    jmp 3b
    .size f, .-f
"""


class MachineCode(unittest.TestCase):
    def look(self, **parts):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['clang', '-c', '-x', 'assembler', '-', '-o', t + '/x.o'], input=CODE.format(**parts), text=True, check=True)
            insns = machine_code.disassemble(t + '/x.o', 'f')
        places = machine_code.like(insns, ['or (%rcx),%rax', 'mov %rax,0x0(%r13)'])
        self.assertEqual(len(places), 1)
        return machine_code.origin(insns, places[0], '13')

    def test_all_ways_set_it(self):
        text = '\n'.join(self.look(store='mov %r13, 0x8(%rsp)', other='jne 4b\n mov %rbx, 0x8(%rsp)'.replace('4b', '4f')))
        self.assertIn('jumps from 1 places lead there', text)
        self.assertIn('%r13 can have been set by 2 instructions\n', text)
        self.assertIn('0x8(%rsp) can have been set by 2 instructions\n', text)

    def test_a_way_that_sets_nothing_is_named(self):
        text = '\n'.join(self.look(store='mov %r13, 0x8(%rsp)', other='jne 4f'))
        self.assertIn('0x8(%rsp) can have been set by 1 instructions, or by none at all', text)


if __name__ == '__main__':
    unittest.main()
