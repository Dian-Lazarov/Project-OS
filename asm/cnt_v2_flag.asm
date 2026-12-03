; Version 2: Shared counter with a naive shared lock flag (busy-waiting)
; Demonstrates that non-atomic check-then-set still suffers from race conditions.

SHARED cnt2
SHARED lock2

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

        ; Entry protocol (non-atomic test and set)
wait_l: LDS  lock2
        JNZ  wait_l
        LDA  one
        STS  lock2

        ; Critical section
        LDS  cnt2
        ADD  one
        STS  cnt2

        ; Exit protocol
        LDA  zero
        STS  lock2

        LDA  i
        ADD  one
        STA  i
        JMP  loop

done:   LDS  cnt2
        OUT
        LDA  nl
        OUTC
        HALT
