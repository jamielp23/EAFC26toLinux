import os
import subprocess
import tempfile
import unittest

SOURCE = os.path.join(os.path.dirname(__file__), '..', 'game', 'unset_slots.cpp')
CODE = """
    .globl wrong, right
    .type wrong, @function
wrong:                      # one way sets the place at 8, but not the one that leads to the read
    push %rbx
    sub $0x20, %rsp
    test %edi, %edi
    je 1f
    mov %rdi, 0x8(%rsp)
    jmp 2f
1:  mov 0x8(%rsp), %rdx
    mov %rax, (%rdx)
2:  add $0x20, %rsp
    pop %rbx
    ret
    .size wrong, .-wrong
    .type right, @function
right:                      # set on the way to the read, in a loop, by a wide store and through its address
    push %rbx
    sub $0x60, %rsp
    vmovups %ymm0, 0x20(%rsp)
    lea 0x40(%rsp), %rdi
    call other
1:  mov %rax, 0x8(%rsp)
    add 0x38(%rsp), %rax
    add 0x48(%rsp), %rax
    test %eax, %eax
    jne 1b
    mov 0x8(%rsp), %rcx
    add $0x60, %rsp
    pop %rbx
    ret
    .size right, .-right
    .type wide, @function
wide:                       # a stack of 1 GB, as deep as a mistake could make it: no memory for all of it at once
    sub $0x40000000, %rsp
    mov %rax, 0x20000008(%rsp)
    mov 0x20000008(%rsp), %rcx
    mov 0x10000008(%rsp), %rdx
    add $0x40000000, %rsp
    ret
    .size wide, .-wide
"""


class UnsetSlots(unittest.TestCase):
    def test_only_the_wrong_one(self):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['clang++', '-std=c++20', '-O1', SOURCE, '-o', t + '/check'], check=True)
            subprocess.run(['clang', '-c', '-x', 'assembler', '-', '-o', t + '/x.o'], input=CODE, text=True, check=True)
            text = subprocess.run(['objdump', '-d', '--no-show-raw-insn', t + '/x.o'], capture_output=True, text=True, check=True).stdout
            r = subprocess.run([t + '/check', '3'], input=text, capture_output=True, text=True, check=True)
        self.assertRegex(r.stdout, r'^big wrong 3\nwrong [0-9a-f]+: mov +0x8\(%rsp\),%rdx\nwide [0-9a-f]+: mov +0x10000008\(%rsp\),%rdx\n$')
        self.assertIn('3 functions, ', r.stderr)


if __name__ == '__main__':
    unittest.main()
