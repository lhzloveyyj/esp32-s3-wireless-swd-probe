	.syntax unified
	.thumb
	.text

	.global n32_program_fast
	.type n32_program_fast, %function
n32_program_fast:
	push {r4-r9, lr}
	mov r4, r0
	adds r5, r0, r1
	mov r6, r2
	movw r7, #0x2000
	movt r7, #0x4002
	movw r8, #0x3000
	movt r8, #0x4000
	movw r0, #0x0123
	movt r0, #0x4567
	str r0, [r7, #4]
	movw r0, #0x89ab
	movt r0, #0xcdef
	str r0, [r7, #4]
	ldr r0, [r7, #0xc]
	orrs r0, r0, #0x14
	str r0, [r7, #0xc]
.Lpage_loop:
	cmp r4, r5
	bhs .Lprogram_done
	adds r9, r4, #2048
	cmp r9, r5
	bls .Lpage_end_ready
	mov r9, r5
.Lpage_end_ready:
	movw r0, #0xaaaa
	str r0, [r8]
	ldr r0, [r7, #0x10]
	orrs r0, r0, #1
	str r0, [r7, #0x10]
.Lprogram_loop:
	cmp r4, r9
	bhs .Lpage_done
	ldr r0, [r6], #4
	str r0, [r4], #4
.Lprogram_wait:
	ldr r0, [r7, #0xc]
	ands r1, r0, #1
	cmp r1, #0
	bne .Lprogram_wait
	ands r0, r0, #0x14
	bne .Lprogram_error
	b .Lprogram_loop
.Lpage_done:
	ldr r0, [r7, #0x10]
	bics r0, r0, #1
	str r0, [r7, #0x10]
	b .Lpage_loop
.Lprogram_done:
	movs r0, #0
	b .Lprogram_clear
.Lprogram_error:
	ldr r0, [r7, #0xc]
	orrs r0, r0, #0x14
	str r0, [r7, #0xc]
	movs r0, #1
.Lprogram_clear:
	ldr r1, [r7, #0x10]
	bics r1, r1, #1
	str r1, [r7, #0x10]
	pop {r4-r9, pc}

	.global n32_checksum
	.type n32_checksum, %function
n32_checksum:
	push {r4-r6, lr}
	mov r4, r0
	adds r5, r0, r1
	movw r2, #0x9dc5
	movt r2, #0x811c
	movs r3, #0
.Lchecksum_loop:
	cmp r4, r5
	bhs .Lchecksum_done
	ldr r0, [r4], #4
	eors r2, r2, r0
	movw r1, #0x0193
	movt r1, #0x0100
	muls r2, r1, r2
	adds r3, r3, r0
	b .Lchecksum_loop
.Lchecksum_done:
	eors r0, r2, r3
	pop {r4-r6, pc}
