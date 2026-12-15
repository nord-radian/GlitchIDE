#pragma once
#include "ui.hpp"

namespace ui {
enum class Icon { Mark, New, Open, Save, Chip, Build, Flash, Run, Stop, Terminal, Chart, Settings, Theme, Search, Project, Alert };

// A 16 px grid keeps the fine strokes aligned with the editor's bitmap grid.
inline void icon(Context& ctx, Icon kind, float x, float y, SDL_Color c) {
    auto line = [&](int a, int b, int u, int v) {
        SDL_SetRenderDrawColor(ctx.renderer, c.r, c.g, c.b, c.a);
        SDL_RenderLine(ctx.renderer, x+a, y+b, x+u, y+v);
    };
    auto box = [&](int a,int b,int w,int h) { fill_rect(ctx,{x+a,y+b,float(w),float(h)},c); };
    auto frame = [&](int a,int b,int w,int h) { stroke_rect(ctx,{x+a,y+b,float(w),float(h)},c); };
    switch (kind) {
    case Icon::Mark:
        box(2,1,13,3); box(0,4,3,9); box(2,12,12,3);
        box(7,7,9,3); box(12,9,3,4); break;
    case Icon::New:
        line(2,1,9,1); line(9,1,13,5); line(9,1,9,5); line(9,5,13,5);
        line(2,1,2,14); line(2,14,7,14); box(11,8,2,8); box(8,11,8,2); break;
    case Icon::Open:
        box(0,3,6,2); box(0,5,14,2); box(0,7,1,7);
        for(int i=0;i<6;++i) box(3-i/3,8+i,13,1);
        break;
    case Icon::Save:
        frame(1,1,14,14); box(4,1,7,5); frame(4,9,8,6); break;
    case Icon::Chip:
        frame(3,3,10,10); box(6,6,4,4);
        for(int i=4;i<=10;i+=3) {box(i,0,1,3); box(i,13,1,3); box(0,i,3,1); box(13,i,3,1);}
        break;
    case Icon::Build:
        for(int i=0;i<3;++i) line(1+i,13,10+i,4);
        for(int i=0;i<4;++i) line(6+i,3,12+i,9);
        line(6,3,10,0); line(7,3,10,1); break;
    case Icon::Flash:
        box(7,0,2,11); for(int i=0;i<2;++i){line(3,6+i,7,10+i);line(8,10+i,12,6+i);}
        box(1,13,14,2); box(1,11,2,2); box(13,11,2,2); break;
    case Icon::Run:
        for(int i=0;i<7;++i) box(3,2+i,2+i* 3/2,1);
        for(int i=0;i<6;++i) box(3,14-i,2+i*3/2,1);
        break;
    case Icon::Stop: box(2,2,12,12); break;
    case Icon::Terminal:
        frame(0,2,16,12); line(3,5,6,8); line(6,8,3,11); box(8,10,5,1); break;
    case Icon::Chart: box(1,9,3,6); box(6,5,3,10); box(11,1,3,14); break;
    case Icon::Settings:
        for(int i=0;i<3;++i){box(1,3+i*5,14,1);box(i==1?9:4,1+i*5,3,5);} break;
    case Icon::Theme:
        for(int i=0;i<14;++i){
            int d=i<7?i:13-i;
            int w=d==0?3:d==1?5:d==2?6:7;
            box(8-w,1+i,w,1); box(7+w,1+i,1,1);
        }
        box(8,1,3,1); box(8,14,3,1); break;
    case Icon::Search:
        frame(1,1,10,10); line(10,10,15,15); line(9,10,14,15); break;
    case Icon::Project:
        frame(1,1,6,5);line(3,6,3,13);line(3,8,8,8);line(3,13,8,13);
        box(8,6,7,4);box(8,11,7,4); break;
    case Icon::Alert:
        line(0,14,7,1);line(8,1,15,14);line(0,14,15,14);box(7,6,2,4);box(7,11,2,2);break;
    }
}
} // namespace ui
