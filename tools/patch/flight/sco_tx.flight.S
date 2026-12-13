.macro STAGE addr, n      @ flight recorder: remember how far this hook got (survives only if patch RAM survives a controller reset)
  push {r0, r1}
  ldr r0, =\addr
  movw r1, #\n
  str r1, [r0]
  pop {r0, r1}
.endm
@ site 0x5FAAC (cybt host->BT parser, PTI dispatch). PTI 7 -> original diag; PTI 3 -> hand the SCO payload to the ROM's native SCO ingress 0x390AA
@ live: r4 payload ptr, r8 len (3+data), r7 ring start, sl ring end, r6 bytes wrapped, sb next read ptr. r4-r11 preserved by callees.
  cmp r1, #7
  beq 1f
  cmp r1, #3
  beq 2f
  ldr ip, =0x5fbb7
  bx ip
1:
  ldr ip, =0x5fb7b
  bx ip
2:
  mov.w fp, #1
  STAGE 0xd6c34, 1
  cmp r8, #3
  blo 9f
  cmp r8, #67
  bhi 9f
  ldr r0, =0xd6000        @ TMP: linearise (ring may wrap)
  mov r1, r4
  sub r2, r8, r6
  ldr ip, =0x81f6f
  blx ip
  cbz r6, 3f
  ldr r0, =0xd6000
  sub r2, r8, r6
  add r0, r2
  mov r1, r7
  mov r2, r6
  ldr ip, =0x81f6f
  blx ip
3:
  ldr r3, =0xd6000
  ldrh r0, [r3]
  ubfx r0, r0, #0, #12    @ connection handle
  ldrb r1, [r3, #2]
  adds r2, r1, #3
  cmp r2, r8
  bne 9f
  ldr r2, =0x202e84       @ handle table, 3 channels
  movs r3, #0
4:
  ldrh ip, [r2, r3, lsl #1]
  cmp ip, r0
  beq 5f
  adds r3, #1
  cmp r3, #3
  blo 4b
  b 9f
5:
  movs r2, #0x28
  mul r2, r2, r3
  ldr r0, =0x2063e4
  add r0, r2              @ TX descriptor of this channel
  ldr r2, =0x662e1
  str r2, [r0]            @ copy fn: plain memcpy (default 0x66295 reads a fixed FIFO byte)
  ldr r1, =0xd6003
  ldr r2, =0xd6000
  ldrb r2, [r2, #2]       @ len
  ldr r3, [r0, #0x14]     @ glitch counter: would this push overflow the TX ring (drops oldest samples)?
  cbz r3, 7f
  ldrh ip, [r3, #0x4e]
  add ip, r2
  ldrh r3, [r3, #0x50]
  cmp ip, r3
  bls 7f
  ldr r3, =0xd6c10      @ overflow: drop the INCOMING packet (never enter the ROM's drop-oldest path)
  ldr ip, [r3]
  adds ip, #1
  str ip, [r3]
  b 8f
7:
  push {r0, r1, r2}
  ldr r0, =0xd6c20        @ TX active flag (arms the underrun counter)
  movs r1, #1
  str r1, [r0]
  pop {r0, r1, r2}
  STAGE 0xd6c34, 2
  ldr ip, =0x390ab
  blx ip
8:
  STAGE 0xd6c34, 3
  ldr r0, =0xd6c00       @ accepted-packet counter, drained by the 133 Hz producer as NCP credits
  ldr r1, [r0]
  adds r1, #1
  cmp r1, #16
  it hi
  movhi r1, #16
  str r1, [r0]
9:
  STAGE 0xd6c34, 0
  cbz r6, 6f
  ldr ip, =0x5fbc1
  bx ip
6:
  ldr ip, =0x5fc51
  bx ip
