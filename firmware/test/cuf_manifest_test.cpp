// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/manifest.hpp"
#include <cassert>
#include <cstdio>
using namespace cuf;
int main(){const char *h="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";char b[160];Manifest m{};
snprintf(b,sizeof b,"CUF1 40mhz-rollback 2 3 4 100 %s\n",h); assert(parseManifest(b,"40mhz-rollback",1,3,4,200,m));assert(!parseManifest(b,"26mhz",1,3,4,200,m));assert(!parseManifest(b,"40mhz-rollback",2,3,4,200,m));assert(!parseManifest(b,"40mhz-rollback",1,3,5,200,m));assert(!parseManifest(b,"40mhz-rollback",1,3,4,99,m));b[0]='X';assert(!parseManifest(b,"40mhz-rollback",1,3,4,200,m));puts("CUFSonde manifest policy: 6 assertions passed");}
