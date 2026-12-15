#include "receiver.h"
#include "spectrum.h"
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>
using namespace rx;
namespace {
constexpr int W=1200, H=760;
using S=std::wstring;
using C=COLORREF;
constexpr C bg=RGB(12,17,24), panel=RGB(22,30,41), edge=RGB(39,51,67), dim=RGB(144,163,184),
    ink=RGB(238,244,249), turquoise=RGB(75,226,203), teal=RGB(19,65,66), red=RGB(255,121,111),
    deep=RGB(7,13,19), yellow=RGB(250,194,102), faint=RGB(90,109,132), control=RGB(35,47,63);
enum Action { LIVE=1, REPLAY, DEMO, RECORD, DIGITAL, ANALOG, CHAIN, GAIN, MIRROR, PD, MINUS, PLUS,
    OFFMINUS, OFFPLUS, ZERO, SCAN, BAND=40, CH=60, TRY=80 };
struct Hit { int id; RECT r; };
S number(double v,int d=1) {wchar_t s[80]; swprintf_s(s,L"%.*f",d,v);return s;}
S wide(const char *s){return S(s,s+strlen(s));}
struct Canvas {
    HDC dc; HBITMAP bmp; HGDIOBJ old; void *bits{};
    Canvas() {
        dc=CreateCompatibleDC(nullptr);
        BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=W;
        bi.bmiHeader.biHeight=-H; bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32;
        bmp=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&bits,nullptr,0);
        old=SelectObject(dc,bmp); SetBkMode(dc,TRANSPARENT);
    }
    ~Canvas(){SelectObject(dc,old);DeleteObject(bmp);DeleteDC(dc);}
    void box(int x,int y,int w,int h,C col,int radius=0) {
        auto b=CreateSolidBrush(col);
        if(radius) {
            auto prev=SelectObject(dc,b);auto p=SelectObject(dc,GetStockObject(NULL_PEN));
            RoundRect(dc,x,y,x+w+1,y+h+1,2*radius,2*radius);
            SelectObject(dc,p); SelectObject(dc,prev);
        } else {RECT r{x,y,x+w,y+h};FillRect(dc,&r,b);}
        DeleteObject(b);
    }
    void label(const S& s,int x,int y,int w,int h,int size=16,C color=ink,int weight=400,
               int align=DT_LEFT,const wchar_t *family=L"Microsoft YaHei UI") {
        auto font=CreateFontW(-size,0,0,0,weight,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,family);
        auto prev=SelectObject(dc,font);
        RECT r{x,y,x+w,y+h};SetTextColor(dc,color);
        DrawTextW(dc,s.c_str(),int(s.size()),&r,DT_NOPREFIX|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|align);
        SelectObject(dc,prev);DeleteObject(font);
    }
    void video(const Picture &p,int x,int y,int w,int h) {
        const int aw=p.widescreen?16:p.w, ah=p.widescreen?9:p.h;
        int dw=std::min(w,h*aw/ah),dh=std::min(h,w*ah/aw);
        x+=(w-dw)/2; y+=(h-dh)/2;
        BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=p.w;
        bi.bmiHeader.biHeight=-p.h;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;
        SetStretchBltMode(dc,COLORONCOLOR);
        StretchDIBits(dc,x,y,dw,dh,0,0,p.w,p.h,p.bgra.data(),&bi,DIB_RGB_COLORS,SRCCOPY);
    }
    bool save(const fs::path &p) {
        GdiFlush(); Picture pic;pic.w=W;pic.h=H;
        pic.bgra.assign(static_cast<uint32_t*>(bits),static_cast<uint32_t*>(bits)+W*H);
        return save_bitmap(p,pic);
    }
};

struct Window {
    Canvas c; HWND hwnd{}; Receiver rx{app_dir()};
    Config cfg, other, current;
    bool closing=false, stopping=false, hasRun=false, wasRunning=false, followScan=false;
    int hover=0,down=0,band=2,channel=0,otherBand=0,otherChannel=3;
    const S order=L"RFABEL";
    std::vector<Hit> hits;
    uint64_t tick=0, pastIQ=0, pastFrames=0, lastPicture=0, shownFrames=0;
    double fps=0, rate=0;
    S backend=check_backend();
    Window() {
        cfg.hdz=false; cfg.mhz=5865; cfg.gain=1; cfg.chain=0;
        other.gain=2; // HDZero, short-range bench: start at 4/4 to avoid clipping.
    }
    int hit(POINT p) const {for(auto &h:hits) if(PtInRect(&h.r,p)) return h.id; return 0;}
    void button(int id,S s,int x,int y,int w,int h,bool sel=false,bool enabled=true,int big=0,int size=15) {
        C fill=sel?teal:control,fg=sel?turquoise:ink;
        if(enabled && id==hover) fill=sel?RGB(22,87,86):RGB(51,68,89);
        if(big==1) { fill=id==hover?RGB(116,244,220):turquoise; fg=deep; }
        if(big==2) { fill=RGB(90,40,45); fg=red; }
        if(enabled && id==down) fill=RGB(48,110,115);
        if(!enabled) {fill=RGB(28,38,51);fg=sel?RGB(79,160,151):faint;}
        c.box(x,y,w,h,fill,6);
        if(sel && enabled && !big) c.box(x+8,y+h-3,w-16,2,turquoise);
        c.label(s,x+1,y,w-2,h,size,fg,big||sel?700:500,DT_CENTER);
        if(enabled) hits.push_back({id,RECT{x,y,x+w,y+h}});
    }
    void choose() {
        for(auto &ch:kp::fpv_channels()) if(ch.name[0]==order[band] && ch.name[1]=='1'+channel)
            cfg.mhz=unsigned(ch.mhz);
    }
    void channelAt(unsigned mhz,int &b,int &ch) const {
        ch=-1;
        if(auto match=kp::nearest_channel(mhz,0.1)) {
            b=int(order.find(match->name[0]));
            ch=match->name[1]-'1';
        }
    }
    void followResult(const State &s,bool busy) {
        if(!followScan) return;
        // Commit at most once, including a completion between the last paint and Stop.
        if(s.found && !s.scanning && s.tunedMHz) {
            current.mhz=cfg.mhz=s.tunedMHz;
            if(current.hdz) current.mirror=cfg.mirror=s.selectedMirror;
            cfg.offsetKHz=0;
            channelAt(cfg.mhz,band,channel);
            followScan=false;
        } else if(!busy) followScan=false;
    }
    void start(Config in) {
        if(rx.running()) return;
        followScan=in.scan;
        current=in; stopping=false; hasRun=wasRunning=true; pastIQ=pastFrames=shownFrames=0;tick=GetTickCount64();
        fps=rate=0; lastPicture=0;rx.start(in);
    }
    void action(int id) {
        if(!id||closing) return;
        if(id==LIVE && rx.running()) {stopping=true;rx.stop();return;}
        if(id==RECORD && rx.running() && current.source==Source::Live) {
            const auto s=rx.state();
            if(!stopping && s.samples && !s.scanning && (!current.scan || s.found)) rx.record();
            return;
        }
        if(rx.running()) return;
        if(followScan) followResult(rx.state(),false);
        if(id>=TRY && id<TRY+4) {
            Config d;d.source=Source::Demo;d.demo=id-TRY;d.hdz=(d.demo==0 || d.demo==3);start(d);return;
        }
        if(id>=CH && id<CH+8) {channel=id-CH;choose();return;}
        if(id>=BAND && id<BAND+6) {band=id-BAND; if(channel<0)channel=3; choose();return;}
        switch(id) {
        case DIGITAL: case ANALOG:
            if(cfg.hdz!=(id==DIGITAL)) {
                std::swap(cfg,other);
                std::swap(band,otherBand);
                std::swap(channel,otherChannel);
                hasRun=false;
            }
            break;
        case CHAIN: cfg.chain^=1;break;
        case GAIN: cfg.gain=(cfg.gain+1)%5;break;
        case MIRROR: cfg.mirror=!cfg.mirror;break;
        case PD: cfg.suppress=!cfg.suppress;break;
        case MINUS: case PLUS: {
            cfg.mhz=std::clamp(int(cfg.mhz)+(id==PLUS?1:-1),5300,5990);channel=-1;
            for(auto &ch:kp::fpv_channels()) if(ch.name[0]==order[band] && ch.mhz==cfg.mhz)channel=ch.name[1]-'1';
            break;
        }
        case OFFMINUS: case OFFPLUS:
            cfg.offsetKHz=std::clamp(cfg.offsetKHz+(id==OFFPLUS?100:-100),-4000,4000);break;
        case ZERO: cfg.offsetKHz=0;break;
        case SCAN:
            {auto d=cfg; d.scan=true; d.offsetKHz=0; start(d);}
            break;
        case LIVE:start(cfg);break;
        case REPLAY: {
            OPENFILENAMEW dialog{}; wchar_t path[32768]{};
            dialog.lStructSize=sizeof dialog;dialog.hwndOwner=hwnd;dialog.lpstrFile=path;dialog.nMaxFile=32768;
            dialog.lpstrFilter=L"IQ  ·  40 MS/s  CS16 LE\0*.cs16;*.iq;*.bin\0All files\0*.*\0";
            dialog.lpstrTitle=L"选择单路交错 IQ 文件，40 MS/s";
            dialog.Flags=OFN_FILEMUSTEXIST|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST;
            if(GetOpenFileNameW(&dialog)) {auto d=cfg; d.input=path; d.source=Source::File; start(d);}
            break;
        }
        case DEMO: {
            auto menu=CreatePopupMenu();
            AppendMenuW(menu,MF_STRING,TRY,L"HDZero   ·   720p60");
            AppendMenuW(menu,MF_STRING,TRY+3,L"HDZero   ·   540p60 窄带");
            AppendMenuW(menu,MF_STRING,TRY+1,L"模拟图传   ·   NTSC");
            AppendMenuW(menu,MF_STRING,TRY+2,L"模拟图传   ·   PAL");
            RECT rc;GetClientRect(hwnd,&rc); POINT p{LONG(rc.right*1150/W),LONG(rc.bottom*648/H)};
            ClientToScreen(hwnd,&p);
            int a=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTALIGN|TPM_BOTTOMALIGN,p.x,p.y,0,hwnd,nullptr);
            DestroyMenu(menu);if(a) action(a);break;
        }}
    }
    void meter(const S& name,const S& value,const S& unit,int x,int w,C col=ink) {
        c.label(name,x,637,w,23,14,dim);
        c.label(value,x,662,w,38,27,col,600,DT_LEFT,L"Segoe UI");
        c.label(unit,x,699,w,22,13,dim);
    }

    void scanPanel(const State& s) {
        const int x=214,width=428;
        c.label(current.hdz?L"正在搜索 HDZero":L"正在搜索模拟图传",64,195,728,35,18,dim,500,DT_CENTER);
        const S freq=s.tunedMHz?std::to_wstring(s.tunedMHz)+L" MHz":L"—";
        c.label(freq,64,235,728,78,52,ink,600,DT_CENTER,L"Segoe UI");
        c.box(x,331,width,7,edge,4);
        if(s.scanTotal && s.scanIndex) {
            int fill=int(width*std::min(s.scanIndex,s.scanTotal)/s.scanTotal);
            c.box(x,331,std::max(6,fill),7,turquoise,4);
        }
        c.label(L"频点   "+std::to_wstring(s.scanIndex)+L" / "+std::to_wstring(s.scanTotal),
                x,350,200,30,16,turquoise,600);
        c.label(current.hdz?L"验证 HDZero 视频帧":s.scanIndex<s.scanTotal?L"频谱初筛":L"最佳行同步   "+number(s.bestLine,1)+L"%",x+200,350,width-200,30,16,ink,500,DT_RIGHT);
        c.label(s.detail.empty()?L"正在准备接收设备":s.detail,52,399,752,30,15,dim,400,DT_CENTER);
    }
    void render(const State *preview=nullptr) {
        const bool busy=preview || rx.running();
        auto s=preview?*preview:hasRun?rx.state():State{}; hits.clear(); auto now=GetTickCount64();
        followResult(s,busy);
        const bool scanning=busy && s.scanning && !s.error;
        const bool missed=!busy && s.noSignal;
        const bool retain=!busy && s.picture && (current.hdz || current.source!=Source::Live);
        const auto &mode=hasRun && (busy||retain)?current:cfg;
        const unsigned mhz=busy && s.tunedMHz?s.tunedMHz:mode.mhz;
        if(s.frames!=shownFrames) {lastPicture=now;shownFrames=s.frames;}
        if(!s.samples || s.samples<pastIQ || s.frames<pastFrames) {
            tick=now; pastIQ=s.samples; pastFrames=s.frames; fps=rate=0;
        }
        if(now-tick>=600) {
            const double dt=double(now-tick)/1000;
            fps=(s.frames-pastFrames)/dt;rate=(s.samples-pastIQ)/dt/1e6;
            pastFrames=s.frames;pastIQ=s.samples;tick=now;
        }
        const bool locked=busy && !scanning && !stopping && s.locked && lastPicture && now-lastPicture<500;
        const bool showPicture=s.picture && !scanning && ((busy && mode.hdz) || locked || retain);
        C status=s.error?red:locked?turquoise:busy?yellow:dim;
        c.box(0,0,W,H,bg);
        c.box(0,72,W,1,edge);
        for(int i=0;i<5;++i) {int h=8+(2-abs(i-2))*11;c.box(27+8*i,36-h/2,5,h,turquoise,2);}
        c.label(L"SkyTune FPV",82,12,195,45,25,ink,700);
        c.box(277,23,1,25,edge);
        c.label(L"MT7921AU   /   USB 3",297,17,290,38,16,dim,600,DT_LEFT,L"Segoe UI");
        c.label(backend,620,16,350,40,15,dim,400,DT_RIGHT);
        c.box(996,16,180,40,panel,20);
        c.box(1014,31,10,10,status,5);
        c.label(stopping?L"正在停止":s.phase,1035,16,132,40,15,status,600);

        c.box(24,92,808,515,panel,12);
        c.box(25,93,806,454,deep,10);
        if(showPicture) {
            c.video(*s.picture,26,94,804,452);
            if(!locked) {
                c.box(40,108,156,32,panel,5);
                c.label(busy?L"信号中断 · 保留画面":L"末帧 · 未在接收",41,108,154,32,13,yellow,600,DT_CENTER);
            }
        } else {
            for(int i=0;i<17;++i) for(int j=0;j<9;++j)
                c.box(67+i*45,137+j*45,2,2,RGB(24,40,53));
            for(int i=0;i<4;++i) {
                int x=i%2?754:75,y=i>1?501:137;
                c.box(x,y,26,2,faint);c.box(x+(i%2?24:0),y+(i>1?-24:0),2,26,faint);
            }
            if(scanning) scanPanel(s);
            else {
                for(int i=0;i<15;++i) {
                    int h[]={5,10,15,7,25,43,21,57,37,15,29,18,9,14,6};
                    c.box(368+i*8,237-h[i]/2,4,h[i],busy?turquoise:faint,2);
                }
                const bool waiting=busy && !mode.hdz && mode.source==Source::Live && s.samples && !s.error;
                S title=s.error?s.phase:missed?(mode.hdz?L"未找到稳定的 HDZero 视频":L"未找到稳定的模拟视频"):waiting?L"尚未锁定行同步":
                        busy?(s.samples?L"正在搜索视频同步":s.phase):L"准备接收视频";
                S hint=missed?L"检查图传电源和天线，尝试切换接收链或选用弱信号增益":
                       waiting?L"检查发射频率，或停止接收后重新搜台":
                       s.error||busy?s.detail:mode.hdz?L"点击“自动搜台”查找 HDZero，已知频道可手动接收":
                       L"点击“自动搜台”查找模拟视频，已知频率可手动接收";
                c.label(title,64,287,728,43,25,ink,600,DT_CENTER);
                c.label(hint,52,335,752,31,16,s.error?red:dim,400,DT_CENTER);
                if(!busy && !s.error && !missed) {
                    button(TRY,L"试播 HDZero",276,389,144,42,false,true,0,15);
                    button(TRY+1,L"试播模拟图传",436,389,144,42,false,true,0,15);
                }
                if(missed) c.label(s.detail,52,384,752,28,14,dim,400,DT_CENTER);
                else if(s.error) c.label(L"详细记录请查看程序旁的 logs 文件夹",82,384,696,28,14,dim,400,DT_CENTER);
            }
        }
        S src=mode.source==Source::Live?std::to_wstring(mhz)+L" MHz":mode.source==Source::Demo?L"合成 IQ":L"本地 IQ";
        c.box(42,561,82,30,locked?teal:edge,6);
        c.label(scanning?L"搜台中":locked?L"已锁定":busy?L"等待锁定":L"未接收",42,561,82,30,14,status,600,DT_CENTER);
        c.label((mode.hdz?L"HDZero   /   ":L"模拟   /   ")+src,142,550,272,51,17,ink,600);
        S frame=showPicture?s.format:L"";
        if(showPicture) frame+=L"    "+std::to_wstring(s.picture->w)+L" × "+std::to_wstring(s.picture->h);
        if(!frame.empty()) frame+=L"    |    "+number(busy?fps:0,0)+L" fps";
        else frame=mode.hdz?L"宽带 / 窄带自动识别":L"NTSC / PAL 自动识别";
        if(!mode.hdz && locked) frame+=s.colour?L"    |    彩色已锁":L"    |    色彩未锁";
        c.label(frame,410,550,399,51,15,!mode.hdz && locked && !s.colour?yellow:dim,500,DT_RIGHT);
        c.box(24,623,808,113,panel,12);
        for(int x:{220,423,622}) c.box(x,642,1,73,edge);
        meter(L"IQ 输入",busy&&rate>0?number(rate,2):L"—",L"MS/s  ·  目标 40",45,164,busy&&rate>0&&rate<38?yellow:ink);
        if(mode.hdz) {
            const bool hot=s.consumed && s.clipped>.02;
            meter(hot?L"接近过载 · 请降增益":L"输入电平",s.consumed?number(s.level):L"—",
                  hot?L"dBFS  ·  近满幅 "+number(s.clipped*100,1)+L"%":L"dBFS  ·  峰值 "+(s.consumed?number(s.peak):S(L"—")),243,168,
                  hot || s.peak>=-.1?yellow:ink);
            meter(L"星座误差",s.picture?number(s.evm):L"—",L"dB  ·  "+number(s.ppm,1)+L" ppm",446,160,locked?turquoise:ink);
        } else {
            const bool data=(busy || retain || missed) && (s.consumed || s.scanIndex);
            const bool hot=data && s.clipped>.02;
            meter(hot?L"接近过载 · 请降增益":L"去直流电平",data?number(s.ac):L"—",
                  hot?L"dBFS  ·  近满幅 "+number(s.clipped*100,1)+L"%":L"dBFS  ·  直流 "+(data?number(s.dc):S(L"—")),243,168,
                  hot?yellow:ink);
            meter(L"行同步",data?number(s.line)+L"%":L"—",
                  L"同步信噪比  "+(data?number(s.syncSnr)+L" 倍":S(L"—")),446,160,locked?turquoise:ink);
        }
        meter(L"源断流 / 队列丢块",std::to_wstring(s.gaps)+L" / "+std::to_wstring(s.overflow),
              L"丢帧 "+std::to_wstring(s.dropped)+L"  ·  连零 "+std::to_wstring(s.blanks),645,171,
              (s.gaps||s.overflow)?yellow:ink);

        c.box(852,92,324,644,panel,12);
        bool edit=!busy && !closing;
        c.label(L"接收模式",872,103,180,32,16,ink,600);
        c.label(L"单路   /   40 MS/s",982,103,174,32,14,dim,400,DT_RIGHT);
        button(DIGITAL,L"HDZero",872,143,138,38,busy?mode.hdz:cfg.hdz,edit);
        button(ANALOG,L"模拟图传",1018,143,138,38,busy?!mode.hdz:!cfg.hdz,edit);
        int shownBand=band,shownChannel=channel;
        if(scanning) channelAt(mhz,shownBand,shownChannel);
        c.label(scanning?L"扫描中":shownChannel<0?L"自定义":L"频道",872,190,72,39,16,ink,600);
        button(MINUS,L"−",965,195,32,30,false,edit);
        c.label(std::to_wstring(scanning?mhz:cfg.mhz)+L" MHz",1000,190,121,39,18,turquoise,600,DT_CENTER,L"Segoe UI");
        button(PLUS,L"+",1124,195,32,30,false,edit);
        for(int i=0;i<6;++i) button(BAND+i,order.substr(i,1),872+i*48,234,44,31,i==shownBand,edit,0,14);
        for(int i=0;i<8;++i) button(CH+i,order.substr(shownBand,1)+std::to_wstring(i+1),
             872+(i%4)*72,273+40*(i/4),68,35,i==shownChannel,edit);
        c.box(872,361,284,1,edge);
        c.label(L"频偏 kHz",872,371,100,33,14,dim);
        button(OFFMINUS,L"−",975,371,40,33,false,edit);
        button(ZERO,scanning?L"0":(cfg.offsetKHz>0?L"+":L"")+std::to_wstring(cfg.offsetKHz),1021,371,89,33,false,edit);
        button(OFFPLUS,L"+",1116,371,40,33,false,edit);
        const wchar_t* gains[]={L"默认增益",L"增益  5 / 7",L"增益  4 / 4",L"增益  5 / 8",L"弱信号  5 / 14"};
        button(GAIN,gains[cfg.gain],872,416,138,35,false,edit);
        button(CHAIN,L"接收链  "+std::to_wstring(cfg.chain),1018,416,138,35,false,edit);
        button(MIRROR,cfg.mirror?L"IQ 镜像   开":L"IQ 镜像   关",872,459,138,35,cfg.mirror,edit,0,14);
        button(PD,cfg.suppress?L"抗消隐   开":L"抗消隐   关",1018,459,138,35,cfg.suppress,edit,0,14);
        c.box(872,511,284,1,edge);
        if(!busy) {
            button(SCAN,L"自动搜台",872,528,138,48,false,edit,1,17);
            button(LIVE,L"手动接收",1018,528,138,48,false,edit,0,16);
        } else {
            button(LIVE,stopping?L"停止中…":scanning?L"停止搜台":mode.source==Source::Live?L"停止接收":L"停止播放",
                   872,528,284,48,false,!stopping&&!closing,2,17);
        }
        button(RECORD,L"录 1 秒 IQ",872,586,138,39,false,busy && current.source==Source::Live &&
               s.samples && !stopping && !s.scanning && (!current.scan || s.found));
        button(REPLAY,L"打开 IQ 文件",1018,586,138,39,false,edit);
        button(DEMO,L"离线试播    /    四种信号",872,635,284,38,false,edit,0,14);
        c.label(!s.capture.empty()?s.capture:scanning?L"空格或 Esc 停止搜台":busy?L"停止后可切换频道及接收参数":
                L"S 搜台   ·   空格手动接收   ·   1–8 选台",864,680,300,45,14,
                s.capture.empty()?dim:turquoise,400,DT_CENTER);
    }

    LRESULT dispatch(UINT msg,WPARAM wp,LPARAM lp) {
        switch(msg) {
        case WM_ERASEBKGND:return 1;
        case WM_TIMER: {
            const bool busy=rx.running();
            if(closing && !busy) {DestroyWindow(hwnd);return 0;}
            if(!busy) stopping=false;
            if(busy||wasRunning) InvalidateRect(hwnd,nullptr,FALSE);
            wasRunning=busy;return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;HDC dest=BeginPaint(hwnd,&ps); RECT rc{};GetClientRect(hwnd,&rc);
            render();
            SetStretchBltMode(dest,COLORONCOLOR);
            StretchBlt(dest,0,0,rc.right,rc.bottom,c.dc,0,0,W,H,SRCCOPY); EndPaint(hwnd,&ps); return 0;
        }
        case WM_GETMINMAXINFO: {
            auto m=reinterpret_cast<MINMAXINFO*>(lp);m->ptMinTrackSize={850,580};return 0;
        }
        case WM_LBUTTONDOWN:case WM_LBUTTONUP:case WM_MOUSEMOVE: {
            RECT rc; GetClientRect(hwnd,&rc); if(!rc.right||!rc.bottom) return 0;
            int id=hit({GET_X_LPARAM(lp)*W/rc.right, GET_Y_LPARAM(lp)*H/rc.bottom});
            SetCursor(LoadCursorW(nullptr,id?IDC_HAND:IDC_ARROW));
            if(msg==WM_MOUSEMOVE && hover==id) return 0;
            hover=id;
            if(msg==WM_LBUTTONDOWN) {down=id; SetCapture(hwnd);}
            if(msg==WM_LBUTTONUP) {int prev=down; down=0; ReleaseCapture(); if(id && prev==id) action(id);}
            InvalidateRect(hwnd,nullptr,FALSE);return 0;
        }
        case WM_KEYDOWN:
            if(lp & (1LL<<30)) return 0;
            if(wp==VK_SPACE || (wp==VK_ESCAPE && rx.running())) action(LIVE);
            else if(wp=='S') action(SCAN);
            else if(wp>='1' && wp<='8') action(CH+int(wp-'1'));
            else if(wp=='O') action(REPLAY);else if(wp=='D') action(DEMO);
            InvalidateRect(hwnd,nullptr,FALSE);return 0;
        case WM_CLOSE:
            if(rx.running()) {closing=stopping=true;rx.stop();InvalidateRect(hwnd,nullptr,FALSE);}
            else DestroyWindow(hwnd); return 0;
        case WM_DESTROY:KillTimer(hwnd,1);PostQuitMessage(0);return 0;
        }
        return DefWindowProcW(hwnd,msg,wp,lp);
    }
    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
        Window *win=reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(message==WM_NCCREATE) {
            win=static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            win->hwnd=hwnd; SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(win));
        }
        return win?win->dispatch(message,wp,lp):DefWindowProcW(hwnd,message,wp,lp);
    }
    int run(HINSTANCE app,int cmd) {
        WNDCLASSW wc{};wc.hInstance=app;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.hIcon=LoadIconW(nullptr,IDI_APPLICATION);wc.lpfnWndProc=proc;wc.lpszClassName=L"MT7921.FpvReceiver.2";
        if(!RegisterClassW(&wc)) return 2;
        RECT wa{};SystemParametersInfoW(SPI_GETWORKAREA,0,&wa,0);
        double scale=std::min({1.0*GetDpiForSystem()/96,(wa.right-wa.left-60.)/W,(wa.bottom-wa.top-85.)/H});
        RECT r{0,0,LONG(W*scale),LONG(H*scale)};
        const auto style=WS_OVERLAPPEDWINDOW;
        AdjustWindowRect(&r,style,FALSE);
        int w=r.right-r.left,h=r.bottom-r.top;
        hwnd=CreateWindowW(wc.lpszClassName,L"SkyTune FPV   /   MT7921AU     ·     Windows x64",style,
                   (wa.right+wa.left-w)/2,(wa.top+wa.bottom-h)/2,w,h,nullptr,nullptr,app,this);
        if(!hwnd) return 3;
        SetTimer(hwnd,1,16,nullptr); ShowWindow(hwnd,cmd);UpdateWindow(hwnd);
        MSG msg;while(GetMessageW(&msg,nullptr,0,0)>0){ TranslateMessage(&msg);DispatchMessageW(&msg); }
        return 0;
    }
};
}
int WINAPI wWinMain(HINSTANCE app,HINSTANCE,PWSTR,int cmd) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Window w;
    int argc=0;auto args=CommandLineToArgvW(GetCommandLineW(),&argc);
    // Preselect a channel for a desktop shortcut. Opening a shortcut must
    // never acquire the device or start scanning on its own.
    if(args && (argc==2 || argc==3) && S(args[1])==L"--hdz") {
        w.action(DIGITAL);
        if(argc==3) {
            const S ch=args[2];
            if(ch.size()!=2 || w.order.find(ch[0])==S::npos || ch[1]<L'1' || ch[1]>L'8') {
                LocalFree(args); return 1;
            }
            w.action(BAND+int(w.order.find(ch[0])));
            w.action(CH+int(ch[1]-L'1'));
        }
    }
    if(args && argc==4 && S(args[1])==L"--preview") {
        S name=args[2];fs::path file=args[3];LocalFree(args);
        if(name==L"scan") {
            w.current=w.cfg; w.current.scan=true; w.hasRun=true; w.rate=39.98; w.tick=GetTickCount64();
            State s; s.scanning=true; s.phase=L"自动搜台"; s.detail=L"合成预览   ·   测量各频点的去直流功率和频谱";
            s.scanIndex=24; s.scanTotal=66; s.tunedMHz=5800;
            s.samples=120000000; s.ac=-47.2; s.dc=-39.1;
            w.render(&s);return w.c.save(file)?0:3;
        }
        if(name!=L"idle") {
            if(name!=L"hdz" && name!=L"pal" && name!=L"ntsc") return 1;
            w.action(TRY+(name==L"hdz"?0:name==L"ntsc"?1:2));
            for(int k=0;k<150 && w.rx.running();++k) {
                Sleep(35);w.render();if(w.rx.state().frames>=85 && w.rx.state().locked)break;
            }
            if(!w.rx.state().picture) return 2;
        }
        w.render();return w.c.save(file)?0:3;
    }
    if(args)LocalFree(args);
    return w.run(app,cmd);
}
