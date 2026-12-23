| Self-checking test disk. Reads all 160 tracks through trackdisk.device; every
| track sums to zero. Green grows from the top while it goes well, the
| rest turns red at the first bad track. All green = every byte arrived.
	.text
	.ascii	"DOS\0"
	.long	0, 880
start:	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	%a1,%a4			| trackdisk request
	move.l	#8192,%d0
	move.l	#0x10002,%d1		| MEMF_CHIP|MEMF_CLEAR
	jsr	-198(%a6)
	tst.l	%d0
	beq	fail
	move.l	%d0,%a3			| copper list at a3, data at a3+256
	lea	list(%pc),%a0
	move.l	%a3,%a1
	moveq	#(listend-list)/2-1,%d0
1:	move.w	(%a0)+,(%a1)+
	dbf	%d0,1b
	lea	0xdff000,%a5
	move.l	%a3,0x80(%a5)
	move.w	%d0,0x88(%a5)
	move.w	#0x0020,0x96(%a5)	| no sprites
	move.w	#0x8280,0x96(%a5)	| copper on
	moveq	#0,%d7
next:	move.w	#2,28(%a4)		| CMD_READ
	move.l	#5632,36(%a4)
	lea	256(%a3),%a0
	move.l	%a0,40(%a4)
	move.l	%d7,%d0
	mulu	#5632,%d0
	move.l	%d0,44(%a4)
	move.l	%a4,%a1
	jsr	-456(%a6)		| DoIO
	tst.b	31(%a4)
	bne	bad
	lea	256(%a3),%a0
	moveq	#0,%d0
	move.w	#1407,%d1
2:	add.l	(%a0)+,%d0
	dbf	%d1,2b
	tst.l	%d0
	bne	bad
	addq.w	#1,%d7
	move.b	#60,%d0
	add.b	%d7,%d0
	move.b	%d0,edge-list(%a3)
	cmp.w	#160,%d7
	bne	next
	move.w	#0x00c0,rest+2-list(%a3)
	bra	stop
bad:	move.w	#0x0f00,rest+2-list(%a3)
stop:	move.w	#9,28(%a4)		| TD_MOTOR off
	clr.l	36(%a4)
	move.l	%a4,%a1
	jsr	-456(%a6)
3:	bra	3b
fail:	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	moveq	#-1,%d0
	rts
	.balign	2
list:	.word	0x0100,0x0200,0x0180,0x00c0
edge:	.word	0x3c01,0xfffe
rest:	.word	0x0180,0x0026
	.word	0xffff,0xfffe
listend:
