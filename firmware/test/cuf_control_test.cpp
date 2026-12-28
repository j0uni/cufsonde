// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/control.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace cuf;
int main(){char b[128];const char *nonce="0123456789abcdef";char *mac;uint32_t n;Command c;size_t l;const char *h="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
 snprintf(b,sizeof b,"%s:00000001:scan:%s",nonce,h);assert(parseEnvelope(b,nonce,0,n,c,mac,l)&&c==Command::Scan&&n==1&&l==30);assert(!parseEnvelope(b,nonce,1,n,c,mac,l));assert(!parseEnvelope(b,"abcdef0123456789",0,n,c,mac,l));
 snprintf(b,sizeof b,"%s:00000002:reboot:%s",nonce,h);assert(!parseEnvelope(b,nonce,1,n,c,mac,l));snprintf(b,sizeof b,"%s:00000002:receive:%s",nonce,h);assert(parseEnvelope(b,nonce,1,n,c,mac,l)&&c==Command::Receive);b[strlen(b)-1]='Z';assert(!parseEnvelope(b,nonce,1,n,c,mac,l));puts("CUFSonde MQTT envelope: 6 assertions passed");}
