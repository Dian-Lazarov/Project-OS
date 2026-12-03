; Version 1: Shared counter WITHOUT synchronization (race condition)
; Increments shared variable cnt1 200 times per process.

SHARED cnt1

VAR    i
CONST  zero = 0
CONST  one  = 1
CONST  n    = 200
CONST  nl   = 10

CODE
        LDA  zero
        STA  i
loop:   LDA  i
        LT   n
        JZ   done

        ; Unprotected critical section
        LDS  cnt1
        ADD  one
        STS  cnt1

        LDA  i
        ADD  one
        STA  i
        JMP  loop

done:   LDS  cnt1
        OUT
        LDA  nl
        OUTC
        HALT
