# AudioPrints as an ESP-IDF component. Anywhere else: compile src/slices.c and src/slices_same.c with -Iinclude and -lm; the other files are the older, deprecated prints.
idf_component_register(
    SRCS "src/tones.c" "src/print.c" "src/rough.c" "src/peaks.c" "src/slices.c" "src/slices_same.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES heap log freertos soc
)
