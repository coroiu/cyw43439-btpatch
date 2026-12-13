@ site 0x38704 (inside the LC's SCO RX-complete op 0x38702; r0 = RX descriptor, after "push {r4,r5,r6,lr}").
@ Original 4 bytes: mov r4,r0 ; ldr r5,[r0,#20].
@ In CVSD mode the ROM registers the audio-stream consumer ([0x203554+20*ch]) as desc[+0x10], so completed RX nodes reach the
@ 133 Hz audio task. In transparent (mSBC) mode it does not, and every received 60 B packet is recycled unseen. Register the same
@ consumer for 60-byte RX units so the packets reach the producer hook as well.
  mov r4, r0
  ldr r5, [r0, #20]
  ldr r1, [r0, #16]
  cbnz r1, 9f                 @ consumer already registered (CVSD, or done)
  ldr r1, =0x2062f4           @ RX descriptor table: 3 x 0x28
  subs r2, r0, r1
  blo 9f
  cmp r2, #0x78
  bhs 9f
  cbz r5, 9f
  ldrh r3, [r5, #0x4c]        @ ring unit: only transparent 60-byte units
  cmp r3, #60
  bne 9f
  movs ip, #0x28
  udiv r3, r2, ip             @ channel
  movs ip, #20
  mul r3, r3, ip
  ldr r1, =0x203554           @ audio-stream consumer table entry of this channel
  add r1, r3
  ldr r2, [r1]
  ldr r3, =0x5b0cd            @ sanity: entry must be the ROM's stream object (fn0 = 0x5b0cd)
  cmp r2, r3
  bne 9f
  ldr r2, [r1, #8]
  cbnz r2, 8f                 @ consumer already initialised (earlier link)
  str r5, [r1, #8]            @ ring the frames are returned to
  adds r2, r1, #12
  str r2, [r1, #12]           @ empty circular frame queue {next, prev} = itself
  str r2, [r1, #16]
8:
  str r1, [r0, #16]
9:
  ldr ip, =0x38709
  bx ip
