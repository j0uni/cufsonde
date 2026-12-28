// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/scan_policy.hpp"
#include <cassert>
#include <cstdio>
using namespace cuf;
int main(){
 ScanPolicy p; Observation a{0,"A",true,true,2000,-10,8};
 assert(p.observe(a,1)==ScanAction::Advance); a.channel=1; a.id="B"; a.altitude=1000; a.vertical=4;
 assert(p.observe(a,2)==ScanAction::Advance); a.vertical=-5; a.fresh=false;
 assert(p.observe(a,3)==ScanAction::Advance); a.fresh=true; a.altitude=1500;
 assert(p.observe(a,4)==ScanAction::Lock); assert(p.locked()==1);
 a.altitude=1600; assert(p.observe(a,5)==ScanAction::Stay); a.altitude=1400;
 a.id="C"; assert(p.observe(a,29999)==ScanAction::Stay); assert(p.observe(a,30005)==ScanAction::Release);
 a.id="B"; assert(p.observe(a,30006)==ScanAction::Lock); a.vertical=0.1; a.horizontal=0.4;
 assert(p.observe(a,31000)==ScanAction::Stay); assert(p.observe(a,60000)==ScanAction::Stay);
 assert(p.observe(a,61000)==ScanAction::Release); a.vertical=-2; assert(p.observe(a,61001)==ScanAction::Advance);
 a.id="D"; a.altitude=NAN; assert(p.observe(a,61002)==ScanAction::Advance);
 a.altitude=1400; assert(p.observe(a,UINT32_MAX-100)==ScanAction::Lock); a.packet=false;
 assert(p.observe(a,50)==ScanAction::Stay); assert(p.observe(a,30000)==ScanAction::Release);
 // Any sonde: the first decoded frame with an id locks, high, rising or without a position.
 ScanPolicy q; Observation h{2,"H",true,true,20000,6,10};
 assert(q.observe(h,1)==ScanAction::Advance); assert(q.observe(h,2,1500,true)==ScanAction::Lock); assert(q.locked()==2);
 q.clear(); h.altitude=NAN; assert(q.observe(h,3,1500,true)==ScanAction::Lock);
 q.clear(); h.fresh=false; assert(q.observe(h,4,1500,true)==ScanAction::Lock);
 q.clear(); h.packet=false; assert(q.observe(h,5,1500,true)==ScanAction::Advance);
 h.packet=h.fresh=true; h.id=""; assert(q.observe(h,5,1500,true)==ScanAction::Advance);
 // It is kept on the ground for as long as it transmits; only silence releases it.
 h.id="H"; h.altitude=90; h.vertical=0; h.horizontal=0; assert(q.observe(h,10,1500,true)==ScanAction::Lock);
 for(uint32_t t=1000;t<=300000;t+=1000) assert(q.observe(h,t,1500,true)==ScanAction::Stay);
 h.packet=false; assert(q.observe(h,329999,1500,true)==ScanAction::Stay); assert(q.observe(h,330000,1500,true)==ScanAction::Release);
 // One released as landed under the altitude rule is not barred from this one.
 ScanPolicy r; Observation g{0,"G",true,true,500,-5,1}; assert(r.observe(g,0)==ScanAction::Lock);
 g.vertical=0; g.horizontal=0; assert(r.observe(g,1000)==ScanAction::Stay); assert(r.observe(g,16000)==ScanAction::Stay);
 assert(r.observe(g,31000)==ScanAction::Release); g.vertical=-5; assert(r.observe(g,31001)==ScanAction::Advance);
 assert(r.observe(g,31002,1500,true)==ScanAction::Lock);
 puts("CUFSonde scan policy: all assertions passed");
}
