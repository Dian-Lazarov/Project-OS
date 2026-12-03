; Version 3 (Process 0): Shared counter with Peterson's algorithm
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

        ; Peterson entry protocol for P0: flag0 = 1; turn3 = 1;
        LDA  one
        STS  flag0
        LDA  one
        STS  turn3

        ; while (flag1 != 0 && turn3 == 1) {}
spin0:  LDS  flag1
        JZ   enter0
        LDS  turn3
        EQ   one
        JNZ  spin0

enter0: ; Critical section
        LDS  cnt3
        ADD  one
        STS  cnt3

        ; Peterson exit protocol: flag0 = 0
        LDA  zero
        STS  flag0

        LDA  i
        ADD  one
        STA  i
        JMP  loop

done:   LDS  cnt3
        OUT
        LDA  nl
        OUTC
        HALT
