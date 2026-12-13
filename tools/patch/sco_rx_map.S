@ site 0x5fd5c (mapper default: movs r0,#2; pop {r4,pc}): msg type 0x7086 = SCO packet to host -> PTI 3
  movw r3, #0x7086
  cmp r2, r3
  bne 1f
  ldrb r2, [r1, #2]       @ SCO data len (r0 is clobbered here; r1 = msg+8)
  adds r2, #3             @ + handle(2) + len(1)
  movs r3, #3             @ PTI 3
  ldr ip, =0x5fd79        @ original common tail: r0=PTI; bl 0x5fc54 (r1=msg+8, r2=len)
  bx ip
1:
  movs r0, #2
  pop {r4, pc}
