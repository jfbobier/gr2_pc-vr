.intel_syntax noprefix
.text
.globl _start
_start:
  lea rsp, [rsp-0x80]          # stay clear of the SysV red zone
  pushfq
  push rcx
  push rdx
  mov [rip+cam_slot], rax      # the logical camera (read by the host for pitch / pivot)
  mov rcx, [rip+cur_ptr]       # X block published by the host
  .irp i, 0,1,2,3
  vbroadcastss xmm1, dword ptr [rax+0x20+16*\i]
  vmulps xmm1, xmm1, xmmword ptr [rcx]
  vbroadcastss xmm8, dword ptr [rax+0x24+16*\i]
  vmulps xmm8, xmm8, xmmword ptr [rcx+0x10]
  vaddps xmm1, xmm1, xmm8
  vbroadcastss xmm8, dword ptr [rax+0x28+16*\i]
  vmulps xmm8, xmm8, xmmword ptr [rcx+0x20]
  vaddps xmm1, xmm1, xmm8
  vbroadcastss xmm8, dword ptr [rax+0x2c+16*\i]
  vmulps xmm8, xmm8, xmmword ptr [rcx+0x30]
  vaddps xmm1, xmm1, xmm8
  vmovaps xmmword ptr [rbx+0xc6a0+16*\i], xmm1
  .endr
  mov rdx, [rcx+0x40]          # seq of the X used
  push rdx
  mov rdx, [rip+counter]
  inc rdx
  mov [rip+counter], rdx
  and edx, 15
  shl edx, 6
  lea rcx, [rip+ring]
  add rcx, rdx
  pop rdx
  mov [rcx], rdx
  vmovaps xmm1, xmmword ptr [rbx+0xc6a0]
  vmovaps xmmword ptr [rcx+0x10], xmm1
  vmovaps xmm1, xmmword ptr [rbx+0xc6b0]
  vmovaps xmmword ptr [rcx+0x20], xmm1
  vmovaps xmm1, xmmword ptr [rbx+0xc6c0]
  vmovaps xmmword ptr [rcx+0x30], xmm1
  vpermilps xmm12, xmm11, 0x93 # the game's own instruction at image+0x1022376
  pop rdx
  pop rcx
  popfq
  lea rsp, [rsp+0x80]
  jmp qword ptr [rip+jmp_back]
code_end:
.org 0x300
jmp_back: .quad 0
cur_ptr:  .quad 0
counter:  .quad 0
cam_slot: .quad 0
.org 0x400
xblocks: .fill 0x200,1,0
.org 0x600
ring: .fill 0x400,1,0
