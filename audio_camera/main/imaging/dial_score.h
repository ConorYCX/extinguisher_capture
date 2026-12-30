/* 压力表评分和补光决策。
 * 统计缩小后的表盘环形区域，降低中心金属轴、背景和边缘反光对选图的影响。
 * 评分只用于比较同一轮候选照片。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <math.h>

/* Same 1/8-scale RGB input on the board and in the offline replay. */
typedef struct {
    unsigned width, height;
    uint8_t *gray;
    uint32_t histogram[256], count, total, dark, clipped, glare, color;
    uint32_t center_count, center_clipped, center_glare;
} dial_meter_t;
typedef struct {
    float mean, median, dark, clipped, center_clipped, glare, center_glare, edges, color, score;
} image_quality_t;

/* Samples show a dial about 60% of frame height across. Ignore the shiny
   spindle, outer background and hose. Keep the needle and scale ring. */
// 按距中心的平方距离分区，忽略中心轴和表盘外侧区域。
static inline int dial_zone(const dial_meter_t *m, int x, int y)
{
    int dx = x-(int)m->width/2, dy = y-(int)m->height/2;
    int d = dx*dx+dy*dy, h = (int)m->height;
    if (d < (h/14)*(h/14) || d > (h*28/100)*(h*28/100)) return 0;
    return d < (h/6)*(h/6) ? 1 : 2;
}

static inline void dial_pixel(dial_meter_t *m, unsigned x, unsigned y, const uint8_t *rgb)
{
    unsigned r=rgb[0], g=rgb[1], b=rgb[2], luma=(77*r+150*g+29*b)>>8;
    m->gray[y*m->width+x]=(uint8_t)luma;
    int zone=dial_zone(m,x,y);
    if (!zone) return;
    unsigned rb = r<b ? r : b;
    bool glare = luma>=225 || (rb>=180 && g*100<rb*85);
    ++m->count;
    ++m->histogram[luma];
    m->total+=luma;
    m->dark+=luma<24;
    m->clipped+=luma>=245;
    m->glare+=glare;
    if (zone==1) {
        ++m->center_count;
        m->center_clipped+=luma>=245;
        m->center_glare+=glare;
    } else if (!glare && luma>32 && (r>b+22 || g>b+22)) ++m->color;
}

// 合并纹理、颜色和亮度指标，扣除过暗与高光损失造成的分数。
static bool dial_score(const dial_meter_t *m, image_quality_t *q, unsigned light)
{
    if (!m->gray || !m->center_count || !m->count) return false;
    unsigned edges=0, sum=0;
    for (unsigned y=1; y+1<m->height; ++y) {
        for (unsigned x=1; x+1<m->width; ++x) {
            if (!dial_zone(m,x,y)) continue;
            unsigned i=y*m->width+x;
            int grad=abs(m->gray[i-1]-m->gray[i+1])+abs(m->gray[i-m->width]-m->gray[i+m->width]);
            edges+=grad>=24;
        }
    }
    for (unsigned i=0;i<256;++i) {
        sum+=m->histogram[i];
        if (sum*2>=m->count) { q->median=(float)i; break; }
    }
    q->mean=(float)m->total/m->count;
    q->edges=100.f*edges/m->count;
    q->color=100.f*m->color/m->count;
    q->dark=100.f*m->dark/m->count;
    q->glare=100.f*m->glare/m->count;
    q->clipped=100.f*m->clipped/m->count;
    q->center_glare=100.f*m->center_glare/m->center_count;
    q->center_clipped=100.f*m->center_clipped/m->center_count;
    q->score=100.f-0.38f*fabsf(q->median-108.f)-1.5f*q->dark
        -4.f*q->clipped-2.f*q->glare-1.5f*q->center_glare
        +fminf(q->edges,32.f)+0.6f*fminf(q->color,20.f)-0.02f*light;
    if (q->edges<8) q->score-=40;
    return true;
}

// 根据暗部和反射情况选择下一组灯光或曝光，返回假表示停止拍摄。
static bool dial_next(const image_quality_t *q, unsigned *light, int *ae)
{
    if (q->median<58 || q->dark>22) {
        if (*light>=100) return false;
        *light=*light ? 100 : (q->median<25 ? 25 : 10);
    } else if (q->median>165 || q->clipped>1.5f || q->center_glare>6 || q->glare>4) {
        if (*light >= 5) {
            *light /= 5;
            return true;
        }
        if (*ae<=-5) return false;
        *ae = *ae<-3 ? -5 : *ae-2;
    } else if (!*light && (q->edges<8 || (q->color<3 && q->median<90))) {
        *light=10;
    } else return false;
    return true;
}
