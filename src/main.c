#include <stdio.h>

#include "lodepng.h"
#include "stb_image.h"

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("kmc scaffold ok (lodepng %s, stbi ready)\n", LODEPNG_VERSION_STRING);
    return 0;
}
