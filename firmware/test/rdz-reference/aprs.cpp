/* Copyright (C) Hansi Reiser, dl9rdz
 *
 * partially based on dxlAPRS toolchain
 *
 * Copyright (C) Christian Rabler <oe5dxl@oevsv.at>
 *
 * SPDX-License-Identifier:     GPL-2.0+
 */

// Test reference: the formatter and the helpers it calls from RX_FSK/src/aprs.cpp.
#include <stdio.h>
#include <WString.h>
#include <stdlib.h>
#include <math.h>
#include <inttypes.h>
#include "aprs.h"
#include "RS41.h"

extern const char *version_name;

void aprsstr_append(char *b, const char *data)
{
	int blen=strlen(b);
	int len=strlen(data);
	if(blen+len>APRS_MAXLEN) len=APRS_MAXLEN-blen;
	strncat(b, data, len);
}

uint32_t realcard(float x) {
	if(x<0) return 0;
	else return (uint32_t)x;
}

#define FEET (1.0/0.3048)
#define KNOTS (1.851984)

static uint32_t truncc(double r)
{
   if (r<=0.0) return 0UL;
   else if (r>=2.E+9) return 2000000000UL;
   else return (uint32_t)r;
   return 0;
} /* end truncc() */



static uint32_t dao91(double x)
/* radix91(xx/1.1) of dddmm.mmxx */
{
   double a;
   a = fabs(x);
   return ((truncc((a-(double)(float)truncc(a))*6.E+5)%100UL)
                *20UL+11UL)/22UL;
} /* end dao91() */


char b[251];
//char raw[201];
const char *destcall="APRRDZ";

char *aprs_senddata(SondeInfo *si, const char *usercall, const char *objcall, const char *sym) {
	SondeData *s = &(si->d);
	*b=0;
	aprsstr_append(b, *objcall ? objcall : usercall);
	aprsstr_append(b, ">");
	aprsstr_append(b, destcall);
//	if(*objcall) { aprsstr_append(b, ","); aprsstr_append(b, usercall); }
	// uncompressed
	aprsstr_append(b, ":;");
	char tmp[10];
	snprintf(tmp,10,"%s         ",s->id);
	aprsstr_append(b, tmp);
	aprsstr_append(b, "*");
	// time
	int i = strlen(b);
	int sec = s->time % 86400;
	snprintf(b+i, APRS_MAXLEN-1, "%02d%02d%02dh", sec/(60*60), (sec%(60*60))/60, sec%60);
	i = strlen(b);
	//aprsstr_append_data(time, ds);
	int lati = abs((int)s->lat);
	int latm = (fabs(s->lat)-lati)*6000;
	snprintf(b+i, APRS_MAXLEN-i, "%02d%02d.%02d%c%c", lati, latm/100, latm%100, s->lat<0?'S':'N', sym[0]);
	i = strlen(b);
	int loni = abs((int)s->lon);
	int lonm = (fabs(s->lon)-loni)*6000;
	snprintf(b+i, APRS_MAXLEN-i, "%03d%02d.%02d%c%c", loni, lonm/100, lonm%100, s->lon<0?'W':'E', sym[1]);
	if(s->hs>0.5) {
		i=strlen(b);
		snprintf(b+i, APRS_MAXLEN-i, "%03d/%03d", realcard(s->dir+1.5), realcard(s->hs*3.6/KNOTS+0.5));
	}
	if(s->alt>0.5) {
		i=strlen(b);
		snprintf(b+i, APRS_MAXLEN-i, "/A=%06d", realcard(s->alt*FEET+0.5));
	}
	// always use DAO
	i=strlen(b);
	snprintf(b+i, APRS_MAXLEN-i, "!w%c%c!", 33+dao91(s->lat), 33+dao91(s->lon));

	// ??? strcat(b, "&");
	i=strlen(b);
        i += snprintf(b+i, APRS_MAXLEN-i, "Clb=%.1fm/s ", s->vs );
	if( !isnan(s->pressure) ) {
		sprintf(b+strlen(b), "p=%.1fhPa ", s->pressure);
	}
	if( !isnan(s->temperature) ) {
		sprintf(b+strlen(b), "t=%.1fC ", s->temperature);
	}
	if( !isnan(s->relativeHumidity) ) {
		sprintf(b+strlen(b), "h=%.1f%% ", s->relativeHumidity);
	}
	char type[12];
        if ( si->type == STYPE_RS41 && RS41::getSubtype(type, 11, si) == 0 ) {
	    // type was copied to type
        } else {
	    strncpy(type, sondeTypeStr[sonde.realType(si)], 11);  type[11]=0;
        }

	sprintf(b+strlen(b), "%.3fMHz Type=%s ", si->freq, type /* sondeTypeStr[sonde.realType(si)] */ );
	if( s->countKT != 0xffff && s->vframe - s->crefKT < 51 ) {
		sprintf(b+strlen(b), "TxOff=%dh%02dm ", s->countKT/3600, (s->countKT-s->countKT/3600*3600)/60);
	}
	if( TYPE_IS_DFM(si->type) || TYPE_IS_METEO(si->type) ) {
		sprintf(b + strlen(b), "ser=%s ", s->ser);
	}
	sprintf(b + strlen(b), "%s", version_name);
	return b;
}
