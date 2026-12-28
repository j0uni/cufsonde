// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/wifi_policy.hpp"
#include <cassert>
#include <cstdio>
using namespace cuf;
int main(){WifiPolicy p;assert(!p.eligible(0,0));assert(p.eligible(1,0));p.linked(1,0);assert(!p.observe(true,false,29999));assert(p.observe(true,false,30000));assert(!p.eligible(1,30001));assert(p.eligible(2,30001));assert(!p.observe(true,false,31000));p.linked(2,31000);assert(!p.observe(true,true,60000));assert(!p.observe(true,false,89999));assert(p.observe(true,false,90000));assert(!p.eligible(2,90100));assert(p.eligible(1,150000));p.linked(1,UINT32_MAX-100);assert(p.observe(true,false,30000));p.reset();assert(p.eligible(2,0));p.linked(2,0);assert(!p.observe(false,false,999999));puts("CUFSonde broker-aware WiFi failover: 15 assertions passed");}
