// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/provision.hpp"
#include <cassert>
#include <string>
#include <cstdio>
std::string enc(const char *s){std::string a;char h[3];while(*s){snprintf(h,sizeof h,"%02x",(unsigned char)*s++);a+=h;}return a;}
int main(){const char *v[]={"LabWiFi","password123","station-1","60.5","23.8","100","mqtt.example.org","1883","user","secret","sond/station-1/","1"};auto frame=[&]{std::string b="!CUF1";for(auto x:v)b+="|"+enc(x);return b;};cuf::Provision p{};assert(cuf::parseProvision(frame().c_str(),p));assert(!strcmp(p.name,"station-1"));v[2]="bad/name";assert(!cuf::parseProvision(frame().c_str(),p));v[2]="station";v[3]="91";assert(!cuf::parseProvision(frame().c_str(),p));v[3]="61";v[11]="1";v[10]="sond/#/";assert(!cuf::parseProvision(frame().c_str(),p));v[10]="sond/";v[1]="short";assert(!cuf::parseProvision(frame().c_str(),p));v[1]="password123";auto f=frame()+"|"+enc("Second")+"|"+enc("backup123");assert(cuf::parseProvision(f.c_str(),p)&&p.backupCount==1&&!strcmp(p.backups[0].ssid,"Second"));f=frame()+"|"+enc("LabWiFi")+"|"+enc("backup123");assert(!cuf::parseProvision(f.c_str(),p));puts("CUFSonde USB provisioning: 8 assertions passed");}
