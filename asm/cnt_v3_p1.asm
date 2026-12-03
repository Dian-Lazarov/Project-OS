; Version 3 (Process 1): Shared counter with Peterson's algorithm
; Correct mutual exclusion for 2 processes, but uses busy-waiting.

SHARED cnt3
SHARED flag0
SHARED flag1
SHARED turn3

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

        ; Peterson entry protocol for P1: flag1 = 1; turn3 = 0;
        LDA  one
        STS  flag1
        LDA  zero
        STS  turn3

        ; while (flag0 != 0 && turn3 == 0) {}
spin1:  LDS  flag0
        JZ   enter1
        LDS  turn3
        EQ   zero
        JNZ  spin1

enter1: ; Critical section
        LDS  cnt3
        ADD  one
        STS  cnt3

        ; Peterson exit protocol: flag1 = 0
        LDA  zero
        STS  flag1

        LDA  i
        ADD  one
        STA  i
        JMP  loop

done:   LDS  cnt3
        OUT
        LDA  nl
        OUTC
        HALT
