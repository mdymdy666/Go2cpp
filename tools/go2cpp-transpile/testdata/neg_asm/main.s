// 探针汇编：仅为让 go list 的 SFiles 非空，不参与任何编译。
TEXT ·asmAdd(SB),$0-16
	RET
