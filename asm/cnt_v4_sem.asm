; Version 4: Shared counter with Dijkstra semaphore (WAIT / SIGNAL)
; Correct mutual exclusion without busy-waiting; works for N processes.

SHARED cnt4
SEM    mutex4

VAR    i
CONST  zero = 0
CONST  one  = 1
CONST  n    = 200
CONST  nl   = 10

CODE
        ; One-time semaphore initialization to 1
        LDA  one
        SEMINIT mutex4

        LDA  zero
        STA  i
loop:   LDA  i
        LT   n
        JZ   done

        ; Critical section protected by binary semaphore
        WAIT   mutex4
        LDS    cnt4
        ADD    one
        STS    cnt4
        SIGNAL mutex4

        LDA  i
        ADD  one
        STA  i
        JMP  loop

done:   LDS  cnt4
        OUT
        LDA  nl
        OUTC
        HALT
