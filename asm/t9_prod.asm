; Task T9: Producer (writes values 1..10 into shared variable buf)
; Synchronizes with Consumer via semaphores empty and full.

SHARED buf
SEM    empty
SEM    full

VAR    i
CONST  one   = 1
CONST  n     = 10
CONST  ch_P  = 80
CONST  ch_co = 58
CONST  ch_sp = 32
CONST  nl    = 10

CODE
        LDA     one
        STA     i

loop:   LDA     i
        LE      n
        JZ      done

        ; Wait until buffer is empty
        WAIT    empty

        ; Produce item into shared variable buf
        LDA     i
        STS     buf

        ; Print "P: <i>"
        LDA     ch_P
        OUTC
        LDA     ch_co
        OUTC
        LDA     ch_sp
        OUTC
        LDA     i
        OUT
        LDA     nl
        OUTC

        ; Signal that buffer is full
        SIGNAL  full

        LDA     i
        ADD     one
        STA     i
        JMP     loop

done:   ; Wait until consumer reads the last item, then leave empty = 1
        WAIT    empty
        SIGNAL  empty
        HALT
