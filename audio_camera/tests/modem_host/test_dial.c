#include "../../main/imaging/dial_score.h"
#include <assert.h>
#include <stdio.h>

/* The Python replay loads this same file as a DLL. */
#ifdef DIAL_REPLAY
__declspec(dllexport)
#endif
int evaluate(const uint8_t *rgb, int w, int h, float *out)
{
    dial_meter_t m={.width=w,.height=h,.gray=malloc(w*h)};
    if (!m.gray) return -1;
    for (int y=0;y<h;++y)
        for (int x=0;x<w;++x,rgb+=3) dial_pixel(&m,x,y,rgb);
    image_quality_t q={0};
    bool valid=dial_score(&m,&q,0);
    free(m.gray);
    if (!valid) return -1;
    out[0]=q.median; out[1]=q.dark; out[2]=q.glare; out[3]=q.center_glare;
    out[4]=q.edges; out[5]=q.color; out[6]=q.score;
    unsigned light=0; int ae=-1;
    if (!dial_next(&q,&light,&ae)) return 0;
    return light ? (int)light : ae;
}
#ifndef DIAL_REPLAY
int main(void)
{
    static uint8_t rgb[192][256][3];
    float out[7];
    assert(evaluate(&rgb[0][0][0],256,192,out)==25);
    for(int y=0;y<192;++y) for(int x=0;x<256;++x)
        for(int c=0;c<3;++c) rgb[y][x][c]=(x/4)%2?95:135;
    assert(evaluate(&rgb[0][0][0],256,192,out)==0);
    float good=out[6];
    for(int y=0;y<192;++y) for(int x=0;x<256;++x)
        if(x<65 || x>191 || y<37 || y>155)
            for(int c=0;c<3;++c) rgb[y][x][c]=0;
    assert(evaluate(&rgb[0][0][0],256,192,out)==0 && out[6]==good);
    for(int y=65;y<125;++y) for(int x=98;x<158;++x)
        for(int c=0;c<3;++c) rgb[y][x][c]=255;
    assert(evaluate(&rgb[0][0][0],256,192,out)==-3 && out[6]<good);
    image_quality_t reflective={.median=127, .center_glare=17};
    unsigned light=25;
    int ae=-1;
    assert(dial_next(&reflective,&light,&ae) && light==5 && ae==-1);
    puts("DIAL_PASS darkness, detail, background, glare");
}
#endif
