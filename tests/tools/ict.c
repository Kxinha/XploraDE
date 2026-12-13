#include <stdio.h>
#include "icons.h"
int main(int c,char**v){ icons_set_theme(NULL); for(int i=1;i<c;i++) printf("%s %s\n", v[i], icon_get(v[i],32)?"OK":"MISSING"); }
