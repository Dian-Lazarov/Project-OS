; Task T9: Initializer for Producer / Consumer
; Sets empty = 1, full = 0, buf = 0.
; Can also be re-run to demonstrate Section 7.5 (re-init warning).

SHARED buf
SEM    empty
SEM    full

CONST  zero = 0
CONST  one  = 1

CODE
        LDA     one
        SEMINIT empty
        LDA     zero
        SEMINIT full
        LDA     zero
        STS     buf
        HALT
