@ site 0x44130 (task loop: cmp r0,#0x43; beq 0x4414e): route msg type 0x7086 (r0 = type-0x7041 = 0x45) like ACL/event to the host queue
  cmp r0, #0x43
  beq 1f
  cmp r0, #0x45
  beq 1f
  ldr ip, =0x44135        @ original: subw r0,r0,#0xfbf ...
  bx ip
1:
  ldr ip, =0x4414f
  bx ip
