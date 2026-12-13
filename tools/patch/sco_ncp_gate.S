@ site 0x37B04 = NCP aggregator (r0 handle, r1 count, r2 flag). Drop the ROM's own completions for SCO handles (it credits 1/interval and tracks one length);
@ our 133 Hz producer owns SCO credits and sets the flag word 0xD6C08 around its call.
  push {r1, r2, r3}
  ldr r3, =0xd6c08
  ldr r3, [r3]
  cbnz r3, 2f
  ubfx r1, r0, #0, #12
  ldr r3, =0x202e84
  ldrh r2, [r3]
  cmp r1, r2
  beq 1f
  ldrh r2, [r3, #2]
  cmp r1, r2
  beq 1f
  ldrh r2, [r3, #4]
  cmp r1, r2
  beq 1f
2:
  pop {r1, r2, r3}
  ldr r3, =0x202dbc       @ original first instruction (literal pool pointer)
  push {r4, r5}
  ldr ip, =0x37b09
  bx ip
1:
  pop {r1, r2, r3}
  bx lr
