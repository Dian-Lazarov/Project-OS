; Тестов модул за свързване по име
; Декларира dummy на индекс 0 и shared_x на индекс 1.

SHARED dummy
SHARED shared_x

CONST  val_dummy = 999
CONST  val_x     = 42

CODE
        LDA  val_dummy
        STS  dummy
        LDA  val_x
        STS  shared_x
        HALT