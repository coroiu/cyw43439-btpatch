.macro STAGE addr, n      @ flight recorder: remember how far this hook got (survives only if patch RAM survives a controller reset)
  push {r0, r1}
  ldr r0, =\addr
  movw r1, #\n
  str r1, [r0]
  pop {r0, r1}
.endm
@ site 0x5b1fc (voice frame queue handler, 133 Hz): r8 = frame node (PCM at +0x10, 120 B). Send it as 2 x 60 B SCO packets.
  push {r6, r7, sl, fp, lr}
  STAGE 0xd6c30, 1
  push {r0, r1}
  ldr r0, =0xd6c3c
  ldr r1, [r0]
  adds r1, #1
  str r1, [r0]
  pop {r0, r1}
  ldr r6, [r4, #8]
  ldr r0, [r6, #0x1c]
  cmp r0, #0
  beq.w 9f
  ldrh r7, [r0, #2]       @ HCI connection handle
  ldrh r0, [r6, #0x4c]    @ frame bytes: 120 (CVSD PCM, two 60 B packets) or 60 (transparent mSBC, one packet)
  movs r1, #60
  udiv sl, r0, r1
  cmp sl, #1
  it lo
  movlo sl, #1
  cmp sl, #2
  it hi
  movhi sl, #2
  ldr r0, =0x2038cc       @ host-bound ring ctx: skip the mic frame if the ring is nearly full (host busy) -> no back-pressure spin
  ldrd r1, r2, [r0, #0xc]
  add r1, r2
  ldr r2, [r0, #0x14]
  add r6, r1, r2
  adds r0, r6, #0xc
  ldr ip, =0x7baed
  blx ip
  ldr r2, [r0]
  adds r0, r6, #8
  ldr ip, =0x7baed
  blx ip
  ldr r1, [r0]
  mov r0, r2
  ldr ip, =0x5f925
  blx ip                  @ free bytes in ring
  cmp r0, #1024
  bhs 7f
  ldr r1, =0xd6c18        @ mic frame skipped (host-bound ring nearly full)
  ldr r2, [r1]
  adds r2, #1
  str r2, [r1]
  b.w 8f
7:
  STAGE 0xd6c30, 2
  movs r6, #0
1:
  movs r0, #0x50
  ldr ip, =0x1797b
  blx ip                  @ alloc message
  cmp r0, #0
  bne 6f
  ldr r1, =0xd6c1c        @ alloc failure (frame lost)
  ldr r2, [r1]
  adds r2, #1
  str r2, [r1]
  b.w 9f
6:
  STAGE 0xd6c30, 3
  mov fp, r0
  movw r1, #0x7086
  str r1, [r0, #4]
  strh r7, [r0, #8]
  movs r1, #60
  strb r1, [r0, #0xa]
  adds r0, #0xb
  add.w r1, r8, #0x10
  movs r3, #60
  mla r1, r3, r6, r1
  movs r2, #60
  ldr ip, =0x81f6f
  blx ip                  @ memcpy(dst, src, 60)
  mov r0, fp
  ldr ip, =0x1495b
  blx ip                  @ post to host task
  STAGE 0xd6c30, 4
  adds r6, #1
  cmp r6, sl
  blo 1b
8:
  ldr r2, =0x2063e4       @ TX descriptor of channel 0 -> TX ring (objB)
  ldr r2, [r2, #0x14]
  cmp r2, #0
  beq.w 9f
  ldrh r3, [r2, #0x4c]    @ TX ring unit: 120 (CVSD) or 60 (transparent): one voice frame
  ldrh r2, [r2, #0x4e]    @ ring fill in bytes
  mov ip, r3
  ldr r1, =0xd6c20        @ underrun counter: TX active and ring below one frame
  ldr r1, [r1]
  cbz r1, 5f
  cmp r2, ip
  bhs 5f
  ldr r1, =0xd6c14
  ldr r0, [r1]
  adds r0, #1
  str r0, [r1]
5:
  movs r3, #60            @ debug histogram of ring fill in 60 B buckets @0xd6c40
  udiv r3, r2, r3
  cmp r3, #15
  it hi
  movhi r3, #15
  ldr r1, =0xd6c40
  add r1, r1, r3, lsl #2
  ldr r0, [r1]
  adds r0, #1
  str r0, [r1]
  lsl.w r3, ip, #1        @ keep the ring shallow: no credits while it holds more than 2 intervals
  cmp r2, r3
  bhi.w 9f
  ldr r0, =0xd6c00       @ NCP credits for host SCO packets consumed this interval (<= 2)
  ldr r1, [r0]
  cmp r1, #0
  beq.w 9f
  cmp r1, #2              @ credits for the host's packets, paced by this 133 Hz consumption clock
  it hi
  movhi r1, #2
  ldr r2, [r0]
  subs r2, r2, r1
  str r2, [r0]
  str r1, [r0, #4]        @ n
  STAGE 0xd6c30, 5
  ldr ip, =0x45ef
  blx ip                  @ irq off
  mov fp, r0
  mov r0, r7
  ldr r1, =0xd6c04
  ldr r1, [r1]
  movs r2, #1
  ldr r3, =0xd6c08
  str r2, [r3]            @ tell the NCP gate this one is ours
  ldr ip, =0x37b05
  blx ip
  ldr r3, =0xd6c08
  movs r2, #0
  str r2, [r3]
  mov r0, fp
  ldr ip, =0x45f7
  blx ip                  @ irq restore
  STAGE 0xd6c30, 6
9:
  STAGE 0xd6c30, 0
  pop {r6, r7, sl, fp, lr}
  ldrb.w r0, [sb, r5]
  ldr ip, =0x5b201
  bx ip
