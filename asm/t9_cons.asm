; Task T9: Consumer (reads 10 values from shared variable buf and prints their sum)
; Synchronizes with Producer via semaphores empty and full.

SHARED buf
SEM    empty
SEM    full

VAR    i
VAR    item
VAR    sum
CONST  zero  = 0
CONST  one   = 1
CONST  n     = 10
CONST  ch_C  = 67
CONST  ch_S  = 83
CONST  ch_co = 58
CONST  ch_eq = 61
CONST  ch_sp = 32
CONST  nl    = 10

CODE
        LDA     zero
        STA     sum
        LDA     one
        STA     i

loop:   LDA     i
        LE      n
        JZ      done

        ; Wait until buffer is full
        WAIT    full

        ; Consume item from shared variable buf
        LDS     buf
        STA     item

        ; Print "C: <item>"
        LDA     ch_C
        OUTC
        LDA     ch_co
        OUTC
        LDA     ch_sp
        OUTC
        LDA     item
        OUT
        LDA     nl
        OUTC

        ; Accumulate sum
        LDA     sum
        ADD     item
        STA     sum

        ; Signal that buffer is empty
        SIGNAL  empty

        LDA     i
        ADD     one
        STA     i
        JMP     loop

done:   ; Print "S=<sum>" (expected 55 for 1..10)
        LDA     ch_S
        OUTC
        LDA     ch_eq
        OUTC
        LDA     sum
        OUT
        LDA     nl
        OUTC
        HALT
