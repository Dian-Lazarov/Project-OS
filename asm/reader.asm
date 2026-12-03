; Тестов модул за свързване по име
; Декларира shared_x на локален индекс 0 и извежда стойността му.

SHARED shared_x

CONST  nl = 10

CODE
        LDS  shared_x
        OUT
        LDA  nl
        OUTC
        HALT