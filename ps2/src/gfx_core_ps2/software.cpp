#include "gfx.hpp"
#ifdef SC64_PROFILE
#include "ps2_prof.hpp"
#endif
#include <algorithm>
#include <climits>
#include <exception>
#include <stdexcept>
#include <tuple>

namespace sc64::gfx {
namespace {
int floor_div(std::int64_t n,int d) {return n>=0?n/d:-int((-n+d-1)/d);}
int address(int value,unsigned mask,unsigned mode,int maximum,bool copy) {
    if(!copy && ((mode&2) || mask==0))value=std::clamp(value,0,maximum*32);
    int coord=floor_div(value,32);
    if(mask) {
        unsigned bit=std::min(mask,10u);
        if((mode&1) && ((coord>>bit)&1))coord=~coord;
        coord&=((1u<<mask)-1)&1023;
    }
    return coord;
}
int shifted(int v,unsigned shift) {
    v=std::int16_t(v);
    if(shift<=10)return floor_div(v,1<<shift);
    return std::int16_t(v*(1<<(16-shift)));
}
Color sample(const Texture& tex,int s,int t,bool filter,bool copy) {
    if(!tex.background){s=shifted(s,tex.tile.shifts)-tex.tile.sl*8;t=shifted(t,tex.tile.shiftt)-tex.tile.tl*8;}
    auto fetch=[&](int ss,int tt){
        int x,y;
        if(tex.background) {
            x=floor_div(ss,32);y=floor_div(tt,32);
            x=(x%int(tex.width)+tex.width)%tex.width;y=(y%int(tex.height)+tex.height)%tex.height;
        } else {
            x=address(ss,tex.tile.masks,tex.tile.cms,(tex.tile.sh-tex.tile.sl)/4,copy);
            y=address(tt,tex.tile.maskt,tex.tile.cmt,(tex.tile.th-tex.tile.tl)/4,copy);
            return tex.memory ? tex.memory->fetch(tex.tile,x,y,tex.tlut_mode) : Color{};
        }
        return tex.pixels[std::size_t(y)*tex.width+x];
    };
    auto c=fetch(s,t);if(!filter)return c;
    // RDP's three-point interpolation, in 5-bit fractional coordinates.
    int fs=s-floor_div(s,32)*32,ft=t-floor_div(t,32)*32;
    Color a,b,d;int wa,wb,wd;
    if(fs+ft<32) {a=c;b=fetch(s+32,t);d=fetch(s,t+32);wa=32-fs-ft;wb=fs;wd=ft;}
    else {a=fetch(s+32,t+32);b=fetch(s,t+32);d=fetch(s+32,t);wa=fs+ft-32;wb=32-fs;wd=32-ft;}
    return {(a.r*wa+b.r*wb+d.r*wd+16)/32,(a.g*wa+b.g*wb+d.g*wd+16)/32,
            (a.b*wa+b.b*wb+d.b*wd+16)/32,(a.a*wa+b.a*wb+d.a*wd+16)/32};
}
int channel(Color c,unsigned index) {return index==0?c.r:index==1?c.g:index==2?c.b:c.a;}
Color combine(Color tex,const State& state) {
    unsigned hi=state.combine>>32,lo=state.combine;
    unsigned a=hi>>5&15,b=lo>>24&15,c=hi&31,d=lo>>6&7;
    unsigned aa=lo>>21&7,ab=lo>>3&7,ac=lo>>18&7,ad=lo&7;
    // RGB input tables follow angrylion combiner.c set_{suba,subb,mul,add}_rgb_input.
    // kind: 0 subtract A, 1 subtract B, 2 multiply C, 3 add D. Only explicit
    // zero codes return 0; every unmodelled source fails instead.
    auto rgb=[&](unsigned code,unsigned lane,unsigned kind) {
        if(code==1 || code==2)return channel(tex,lane);
        if(code==3)return channel(state.primitive,lane);
        if(code==4)return 0; // rectangle shade is initialized to zero by RSP/RDP
        if(code==5)return channel(state.environment,lane);
        if(code==0)throw std::runtime_error("Combiner depends on unimplemented combined input");
        switch(kind) {
        case 0:
            if(code==6)return 256;
            if(code==7)throw std::runtime_error("Combiner depends on unimplemented noise input");
            return 0; // 8..15
        case 1:
            if(code==6 || code==7)throw std::runtime_error("Combiner depends on unimplemented key center/K4 input");
            return 0; // 8..15
        case 2:
            if(code==8 || code==9)return tex.a;
            if(code==10)return state.primitive.a;
            if(code==11)return 0; // shade alpha
            if(code==12)return state.environment.a;
            if(code<=15)throw std::runtime_error("Combiner depends on unimplemented key scale/combined alpha/LOD/K5 input");
            return 0; // 16..31
        default:
            return code==6?256:0; // 7 is zero
        }
    };
    auto alpha=[&](unsigned code,bool mul) {
        if(code==1 || code==2)return tex.a;
        if(code==3)return state.primitive.a;
        if(code==5)return state.environment.a;
        if(code==6 && !mul)return 256;
        if(code==0 || (code==6 && mul))throw std::runtime_error("Unimplemented alpha LOD/combined input");
        return 0;
    };
    auto calc=[](int a,int b,int c,int d){return std::clamp(((a-b)*c+d*256+128)>>8,0,255);};
    Color result;
    for(unsigned i=0;i<3;++i) {
        int cv=rgb(c,i,2);int v=cv?calc(rgb(a,i,0),rgb(b,i,1),cv,rgb(d,i,3)):std::clamp(rgb(d,i,3),0,255);
        if(i==0)result.r=v;else if(i==1)result.g=v;else result.b=v;
    }
    int av=alpha(ac,true);result.a=av?calc(alpha(aa,false),alpha(ab,false),av,alpha(ad,false)):std::clamp(alpha(ad,false),0,255);
    return result;
}
void dither(Color& c,unsigned mode,int x,int y) {
    static constexpr int magic[]={0,6,1,7,4,2,5,3,3,5,2,4,7,1,6,0};
    static constexpr int bayer[]={0,4,1,5,4,0,5,1,3,7,2,6,7,3,6,2};
    if(mode==3)return;
    if(mode==2)throw std::runtime_error("Noise RGB dither is unsupported");
    int v=(mode==0?magic:bayer)[(y&3)*4+(x&3)];
    for(int* component:{&c.r,&c.g,&c.b})if((*component&7)>v)*component=std::min(255,(*component&248)+8);
}
// COPY alpha compare into a 16-bit target tests bit 0 of each raw 16-bit
// TMEM texel or TLUT entry; BLEND alpha and alpha dither are not used
// (angrylion rasterizer.c render_spans_copy, fetch_qword_copy). Recover that
// bit from the decoded color only where the decode is lossless for it.
bool copy_alpha_bit(const Texture& tex,const Rectangle& r,Color c) {
    // The TLUT mode in force when this rectangle's texels were decoded.
    const unsigned tlut=(r.state.other_hi>>14)&3;
    const bool palette=tlut==2 || tlut==3;
    const auto& t=tex.tile;
    // Tmem::fetch/source_texel reject CI without an RGBA16/IA16 TLUT.
    // RGBA16 alpha decodes to 0/255; IA16 keeps its raw low byte.
    if(t.format==2 && palette)return tlut==2?c.a!=0:(c.a&1)!=0;
    if(!palette && t.size==2 && t.format==0)return c.a!=0;
    if(!palette && t.size==2 && t.format==3)return (c.a&1)!=0;
    // Hardware TLUT applies to non-CI tiles and 4/8/32-bit COPY texels form
    // other halfwords; neither raw value is represented by the decoder.
    throw std::runtime_error("COPY alpha compare needs a 16-bit texel or CI TLUT entry");
}
Color blend(Color color,Color memory,const State& state) {
    unsigned lo=state.other_lo;
    if(!(lo&(1u<<14)))return color;
    unsigned p=lo>>30&3,a=lo>>26&3,m=lo>>22&3,b=lo>>18&3;
    auto input=[&](unsigned code){return code==0?color:code==1?memory:code==2?state.blend:state.fog;};
    Color first=input(p),second=input(m);
    int weight=a==0?color.a:a==1?state.fog.a:a==2?0:0;
    int weight2=b==0?255-weight:b==1?memory.a:b==2?255:0;
    // Full-coverage rectangle baseline. RDP coverage/AA resolve remains explicit
    // debt D-029 until independently measured original target regressions pass.
    if(weight==255)return first;
    auto value=[&](int x,int y){return std::clamp((x*(weight>>3)+y*((weight2>>3)+1))>>5,0,255);};
    return {value(first.r,second.r),value(first.g,second.g),value(first.b,second.b),color.a};
}
}
PixelBounds raster_bounds(const Rectangle& r) {
    return {std::max({0,(r.x0+3)/4,(r.state.scissor.x0+3)/4}),
            std::max({0,(r.y0+3)/4,(r.state.scissor.y0+3)/4}),
            std::min({int(r.target.width),(r.x1+3)/4,r.state.scissor.x1/4}),
            std::min((r.y1+3)/4,r.state.scissor.y1/4)};
}
std::vector<Batch> adjacent_batches(const DrawList& list) {
    std::vector<Batch> batches;
    for(unsigned i=0;i<list.rectangles.size();++i) {
        bool merge=false;
        if(i) {
            const auto& a=list.rectangles[i-1];const auto& b=list.rectangles[i];
            merge=a.texture==b.texture && a.target==b.target && a.state==b.state;
        }
        if(merge)++batches.back().count;else batches.push_back({i,1});
    }
    return batches;
}
RasterPool::RasterPool(unsigned helpers) {
    threads_.reserve(helpers);
    for(unsigned i=0;i<helpers;++i)threads_.emplace_back([this]{work();});
}
RasterPool::~RasterPool() {
    {std::lock_guard lock(mutex_);stop_=true;}
    wake_.notify_all();
    for(auto& thread:threads_)thread.join();
}
unsigned RasterPool::default_helpers() {
    const unsigned cores=std::thread::hardware_concurrency();
    return cores>2?std::min(3u,cores-2):0;
}
void RasterPool::work() {
    std::uint64_t seen=0;
    for(;;) {
        const std::function<void(unsigned)>* job=nullptr;unsigned count=0;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock,[&]{return stop_ || generation_!=seen;});
            if(stop_)return;
            seen=generation_;job=job_;count=count_;
        }
        for(unsigned i;(i=next_.fetch_add(1))<count;)(*job)(i);
        // Every helper checks out of every generation, so job_ stays valid
        // until the caller observes busy_==0.
        std::lock_guard lock(mutex_);
        if(--busy_==0)done_.notify_all();
    }
}
void RasterPool::drain(const std::function<void()>& idle) {
    std::unique_lock lock(mutex_);
    while(busy_) {
        if(!idle){done_.wait(lock);continue;}
        if(done_.wait_for(lock,std::chrono::milliseconds(1),[&]{return busy_==0;}))break;
        lock.unlock();idle();lock.lock();
    }
}
void RasterPool::run(unsigned count, const std::function<void(unsigned)>& job, const std::function<void()>& idle) {
    if(!count)return;
    {
        std::lock_guard lock(mutex_);
        job_=&job;count_=count;next_.store(0);busy_=helpers();++generation_;
    }
    wake_.notify_all();
    try {
        for(unsigned i;(i=next_.fetch_add(1))<count;) {
            job(i);
            if(idle)idle();
        }
        drain(idle);
    } catch(...) {
        // Cancel unstarted jobs; running ones reference caller-owned data.
        next_.store(count);
        drain({});
        throw;
    }
}
namespace {
// An address range of the rendered RAM owned by one job. The last range is
// unbounded so stores outside RDRAM still reach the explicit bounds check.
struct Band {
    std::uint64_t low=0,high=UINT64_MAX;
    std::vector<SoftwareResult::Write> writes;
    std::uint64_t pixels=0;
    // First failure in serial order: rectangle, then pre-pixel checks before
    // pixels, then band. One rectangle has one target, whose stores rise with
    // row-major order, so a lower band holds the earlier pixel and each band
    // stops at its own first failing pixel.
    std::exception_ptr error;
    std::tuple<unsigned,unsigned,std::uint64_t> error_key{};
};
void raster_band(const DrawList& list,std::vector<std::uint8_t>& ram,Band& band,
                 const std::function<void()>* checkpoint,std::atomic<unsigned>& first_error) {
    for(unsigned index=0;index<list.rectangles.size();++index) {
        if(index>first_error.load(std::memory_order_relaxed))return;
        if(checkpoint && *checkpoint)(*checkpoint)();
        const auto& r=list.rectangles[index];
        unsigned phase=0;
        try {
        const unsigned cycle=r.state.other_hi>>20&3;
        if(cycle==1)throw std::runtime_error("Only observed 1-cycle/COPY/FILL is implemented");
        // FILL rectangles own no texture; every other cycle samples one.
        static const Texture no_texture;
        if(cycle!=3 && r.texture>=list.textures.size())throw std::runtime_error("Invalid DrawList texture reference");
        const auto& tex=cycle==3?no_texture:list.textures[r.texture];
        if(r.state.other_lo&0x30)throw std::runtime_error("Depth comparison/update needs new evidence");
        // SETTILESIZE is stored unvalidated; reversed limits have no observed
        // hardware meaning and would give address() an inverted clamp range.
        if(!tex.background && (tex.tile.sh<tex.tile.sl || tex.tile.th<tex.tile.tl))
            throw std::runtime_error("Reversed SETTILESIZE limits need new evidence");
        const auto [x0,y0,x1,y1]=raster_bounds(r);
        if(y1>1024 || y0>1024)throw std::runtime_error("Raster height exceeds budget");
        phase=1;
        const auto require_ram=[&](std::uint64_t a) {
            if(a+2>ram.size())throw std::runtime_error("Framebuffer write outside RDRAM");
        };
        const auto store=[&](std::uint64_t a,std::uint16_t v) {
            ram[a]=v>>8;ram[a+1]=v&255;
            // Retain actual stores, including equal-value stores; alpha rejects
            // produce no write. Native completion commits only these bytes.
            if (!band.writes.empty() && std::uint64_t(band.writes.back().address)
                +band.writes.back().length==a) band.writes.back().length+=2;
            else band.writes.push_back({std::uint32_t(a),2});
            ++band.pixels;
        };
        for(int y=y0;y<y1;++y) {
            if (checkpoint && *checkpoint && (y-y0)%32==0) (*checkpoint)();
            if(x1<=x0)continue;
            // Clip this row to the band: pixel x stores at row+2x.
            const std::uint64_t row=r.target.address+std::uint64_t(y)*r.target.width*2;
            int bx0=x0,bx1=x1;
            if(band.low && band.low>row)bx0=int(std::min<std::uint64_t>(x1,std::max<std::uint64_t>(x0,(band.low-row+1)/2)));
            if(band.high!=UINT64_MAX) {
                if(band.high<=row)continue;
                bx1=int(std::min<std::uint64_t>(x1,(band.high-row+1)/2));
            }
            if(cycle==3) {
                // Raw halfword by address parity (angrylion fbfill_16).
                for(int x=bx0;x<bx1;++x) {
                    const std::uint64_t a=row+std::uint64_t(x)*2;
                    require_ram(a);
                    store(a,std::uint16_t(a&2?r.state.fill:r.state.fill>>16));
                }
                continue;
            }
            for(int x=bx0;x<bx1;++x) {
            std::uint64_t a=row+std::uint64_t(x)*2;
            int dx=x-r.x0/4,dy=y-r.y0/4;
            int s=r.s+floor_div(std::int64_t(r.flip?dy:dx)*r.dsdx,32);
            int t=r.t+floor_div(std::int64_t(r.flip?dx:dy)*r.dtdy,32);
            Color c=r.state.combine==0xfcfffffffffdf6fbULL && cycle==0 ? Color{} :
                sample(tex,s,t,cycle==0 && (r.state.other_hi&(1u<<13)),cycle==2);
            if(cycle==0)c=combine(c,r.state);
            if(cycle==0 && (r.state.other_lo&(1u<<12)) && c.a<32)continue;
            if(r.state.other_lo&1) {
                if(cycle==2) {
                    if(!copy_alpha_bit(tex,r,c))continue;
                } else {
                    if(r.state.other_lo&2)throw std::runtime_error("Dithered alpha compare requires deterministic noise state");
                    if(c.a<r.state.blend.a)continue;
                }
            }
            require_ram(a);
            auto memory=rgba16((ram[a]<<8)|ram[a+1]);
            // Framebuffer reads zero-extend the five RGB bits; TMEM texture
            // fetches replicate them. These are distinct RDP paths.
            memory.r&=248;memory.g&=248;memory.b&=248;
            if(cycle==0){c=blend(c,memory,r.state);dither(c,r.state.other_hi>>6&3,x,y);}
            // COPY writes the fetched palette alpha bit even when alpha compare
            // is disabled. One-cycle stores coverage; full hidden coverage is D-029.
            if(cycle==0)c.a=255;
            store(a,encode_rgba16(c));
            }
        }
        } catch(...) {
            band.error=std::current_exception();band.error_key={index,phase,band.low};
            unsigned current=first_error.load();
            while(index<current && !first_error.compare_exchange_weak(current,index)) {}
            return;
        }
    }
}
}
SoftwareResult render_software(const DrawList& list, const std::function<void()>& checkpoint, RasterPool* pool) {
    SoftwareResult result{list.initial_ram,0,{}};
    std::atomic<unsigned> first_error{UINT_MAX};
    // Parallel ranges need pixel-aligned (even) targets so no two ranges share
    // a byte, and enough work to outweigh dispatch.
    std::uint64_t candidates=0,low=UINT64_MAX,high=0;bool aligned=true;
    for(const auto& r:list.rectangles) {
        const auto b=raster_bounds(r);
        if(b.empty())continue;
        aligned=aligned && r.target.address%2==0;
        candidates+=std::uint64_t(b.x1-b.x0)*std::uint64_t(b.y1-b.y0);
        low=std::min(low,r.target.address+(std::uint64_t(b.y0)*r.target.width+b.x0)*2);
        high=std::max(high,r.target.address+(std::uint64_t(b.y1-1)*r.target.width+b.x1)*2);
    }
    std::vector<Band> bands;
    if(pool && pool->helpers() && aligned && candidates>=parallel_raster_min_pixels) {
        const std::uint64_t count=4*(pool->helpers()+1),span=high-low;
        bands.resize(count);
        for(std::uint64_t i=1;i<count;++i)
            bands[i-1].high=bands[i].low=(low+span*i/count)&~std::uint64_t(1);
        pool->run(unsigned(count),[&](unsigned i){raster_band(list,result.ram,bands[i],nullptr,first_error);},checkpoint);
    } else {
        bands.resize(1);
        raster_band(list,result.ram,bands[0],&checkpoint,first_error);
    }
    const Band* failed=nullptr;
    for(const auto& band:bands)
        if(band.error && (!failed || band.error_key<failed->error_key))failed=&band;
    if(failed)std::rethrow_exception(failed->error);
    for(auto& band:bands) {
        result.written_pixels+=band.pixels;
        result.writes.insert(result.writes.end(),band.writes.begin(),band.writes.end());
    }
    const auto by_address=[](auto x,auto y){return x.address<y.address;};
    if(!std::is_sorted(result.writes.begin(),result.writes.end(),by_address))
        std::sort(result.writes.begin(),result.writes.end(),by_address);
    std::vector<SoftwareResult::Write> merged;
    merged.reserve(result.writes.size());
    for(const auto& w:result.writes) {
        if(!merged.empty() && std::uint64_t(merged.back().address)+merged.back().length>=w.address) {
            const auto end=std::max<std::uint64_t>(std::uint64_t(merged.back().address)+merged.back().length,
                                                  std::uint64_t(w.address)+w.length);
            merged.back().length=std::uint32_t(end-merged.back().address);
        } else merged.push_back(w);
    }
    result.writes=std::move(merged);
    return result;
}

static bool combine_uses_tex(std::uint64_t combine) {
    const unsigned hi = unsigned(combine >> 32), lo = unsigned(combine);
    const unsigned a = (hi >> 5) & 15, b = (lo >> 24) & 15, c = hi & 31, d = (lo >> 6) & 7;
    const unsigned aa = (lo >> 21) & 7, ab = (lo >> 3) & 7, ac = (lo >> 18) & 7, ad = lo & 7;
    auto rgb_tex = [](unsigned code) { return code == 1 || code == 2; };
    auto rgb_c_tex = [](unsigned code) { return code == 1 || code == 2 || code == 8 || code == 9; };
    auto a_tex = [](unsigned code) { return code == 1 || code == 2; };
    return rgb_tex(a) || rgb_tex(b) || rgb_c_tex(c) || rgb_tex(d) ||
           a_tex(aa) || a_tex(ab) || a_tex(ac) || a_tex(ad);
}

#ifdef SC64_PROFILE
static GfxFrameStats g_gfx_stats{};
GfxFrameStats& last_gfx_stats() { return g_gfx_stats; }
void reset_gfx_stats() { g_gfx_stats = GfxFrameStats{}; }
#endif

void render_software_inplace(const DrawList& list, std::span<std::uint8_t> rdram) {
    const std::size_t ram_limit = rdram.size() < 0x800000 ? rdram.size() : 0x800000;
#ifdef SC64_PROFILE
    auto& st = last_gfx_stats();
    st.tex_count = static_cast<std::uint32_t>(list.textures.size());
#endif
    for (const auto& r : list.rectangles) {
        const unsigned cycle = (r.state.other_hi >> 20) & 3;
        const auto [x0, y0, x1, y1] = raster_bounds(r);
        if (cycle == 1) continue;
        if (r.target.format != 0 || r.target.size != 2 || r.target.width == 0 || r.target.width > 1024) continue;
        if (x1 <= x0 || y1 <= y0 || y1 > 1024 || y0 > 1024) continue;
#ifdef SC64_PROFILE
        ++st.rects_total;
        const std::uint64_t rect_px = std::uint64_t(x1 - x0) * std::uint64_t(y1 - y0);
#endif

        if (cycle == 3) {
#ifdef SC64_PROFILE
            const std::uint64_t tf0 = sc64::ps2::prof::now_us();
            ++st.rects_fill;
            st.px_fill += rect_px;
#endif
            for (int y = y0; y < y1; ++y) {
                const std::uint64_t row = r.target.address + std::uint64_t(y) * r.target.width * 2;
                for (int x = x0; x < x1; ++x) {
                    const std::uint64_t a = row + std::uint64_t(x) * 2;
                    if (a + 2 > ram_limit) continue;
                    const std::uint16_t v = std::uint16_t(a & 2 ? r.state.fill : r.state.fill >> 16);
                    rdram[a ^ 3u] = v >> 8;
                    rdram[(a + 1) ^ 3u] = v & 255;
                }
            }
#ifdef SC64_PROFILE
            st.t_fill_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tf0);
#endif
            continue;
        }

        // Fast path for untextured 1-cycle solid/fade rectangles (e.g. 640x480 screen fades!)
        if (cycle == 0 && !combine_uses_tex(r.state.combine)) {
#ifdef SC64_PROFILE
            const std::uint64_t tu0 = sc64::ps2::prof::now_us();
            ++st.rects_untex;
            st.px_untex += rect_px;
#endif
            Color flat = combine(Color{}, r.state);
            const bool alpha_cvg = (r.state.other_lo & (1u << 12)) != 0;
            const bool alpha_cmp = (r.state.other_lo & 1) != 0;
            if ((alpha_cvg && flat.a < 32) || (alpha_cmp && flat.a < r.state.blend.a)) continue;
            const bool do_blend = (r.state.other_lo & (1u << 14)) != 0;
            const unsigned dither_mode = (r.state.other_hi >> 6) & 3;
            flat.a = do_blend ? flat.a : 255;
            const std::uint16_t solid_enc = encode_rgba16({flat.r, flat.g, flat.b, 255});
            for (int y = y0; y < y1; ++y) {
                const std::uint64_t row = r.target.address + std::uint64_t(y) * r.target.width * 2;
                if (row + std::uint64_t(x1) * 2 > ram_limit) continue;
                if (!do_blend && dither_mode == 3) {
                    if ((row & 3u) == 0) {
                        auto* row16 = reinterpret_cast<std::uint16_t*>(rdram.data() + row);
                        for (int x = x0; x < x1; ++x) row16[x ^ 1] = solid_enc;
                    } else {
                        for (int x = x0; x < x1; ++x) {
                            const std::uint64_t a = row + std::uint64_t(x) * 2;
                            rdram[a ^ 3u] = solid_enc >> 8;
                            rdram[(a + 1) ^ 3u] = solid_enc & 255;
                        }
                    }
                } else if (do_blend && ((r.state.other_lo & 0xFFFF0000u) == 0x00500000u) && ((row & 3u) == 0)) {
                    // Ultra-fast 1-cycle alpha blend using native 16-bit halfword access on word-swapped RDRAM
                    const int w1 = flat.a >> 3;
                    const int w2 = ((255 - flat.a) >> 3) + 1;
                    const int fr = flat.r * w1, fg = flat.g * w1, fb = flat.b * w1;
                    const bool fade_to_black = (fr == 0 && fg == 0 && fb == 0);
                    auto* row16 = reinterpret_cast<std::uint16_t*>(rdram.data() + row);
                    for (int x = x0; x < x1; ++x) {
                        const std::uint16_t raw = row16[x ^ 1];
                        if (fade_to_black && raw <= 1u) continue;
                        const int mr = ((raw >> 11) & 31) << 3;
                        const int mg = ((raw >> 6)  & 31) << 3;
                        const int mb = ((raw >> 1)  & 31) << 3;
                        int rr = (fr + mr * w2) >> 5; if (rr > 255) rr = 255;
                        int gg = (fg + mg * w2) >> 5; if (gg > 255) gg = 255;
                        int bb = (fb + mb * w2) >> 5; if (bb > 255) bb = 255;
                        row16[x ^ 1] = static_cast<std::uint16_t>(((rr >> 3) << 11) | ((gg >> 3) << 6) | ((bb >> 3) << 1) | 1u);
                    }
                } else {
                    for (int x = x0; x < x1; ++x) {
                        const std::uint64_t a = row + std::uint64_t(x) * 2;
                        Color c = flat;
                        if (do_blend) {
                            const std::uint16_t raw_mem = (std::uint16_t(rdram[a ^ 3u]) << 8) | rdram[(a + 1) ^ 3u];
                            Color memory = rgba16(raw_mem);
                            memory.r &= 248; memory.g &= 248; memory.b &= 248;
                            c = blend(c, memory, r.state);
                        }
                        if (dither_mode < 2) dither(c, dither_mode, x, y);
                        c.a = 255;
                        const std::uint16_t enc = encode_rgba16(c);
                        rdram[a ^ 3u] = enc >> 8;
                        rdram[(a + 1) ^ 3u] = enc & 255;
                    }
                }
            }
#ifdef SC64_PROFILE
            st.t_untex_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tu0);
#endif
            continue;
        }

        if (r.texture >= list.textures.size()) continue;
        const auto& tex = list.textures[r.texture];
        const bool filter = (cycle == 0) && ((r.state.other_hi & (1u << 13)) != 0);
        const bool copy = (cycle == 2);
        const bool alpha_cmp = (r.state.other_lo & 1) != 0;
        const bool alpha_cvg = (cycle == 0) && ((r.state.other_lo & (1u << 12)) != 0);
        const bool do_blend = (cycle == 0) && ((r.state.other_lo & (1u << 14)) != 0);
        const unsigned dither_mode = (r.state.other_hi >> 6) & 3;
        const bool black_combine = (r.state.combine == 0xfcfffffffffdf6fbULL) && (cycle == 0);
#ifdef SC64_PROFILE
        if (!tex.background) ++st.rects_tmem;
        if (filter) ++st.rects_filtered;
        if (do_blend) ++st.rects_blended;
        if (tex.tile.format == 2 && tex.tile.size == 0) ++st.rects_ci4;
        else if (tex.tile.format == 2 && tex.tile.size == 1) ++st.rects_ci8;
        else if (tex.tile.format == 0 && tex.tile.size == 2) ++st.rects_rgba16;
        else if (tex.tile.format == 3 || tex.tile.format == 4) ++st.rects_ia_i;
#endif

        // Zero-copy direct 16-bit fast path for S2DEX2 BG_COPY and decal BG_1CYC (FMV, menus, map backgrounds!)
        const bool decal_1cyc = (cycle == 0) &&
                                (!do_blend || ((r.state.other_lo & 0xFFFF0000u) == 0x00500000u)) &&
                                (((r.state.combine >> 32) & 31u) >= 16u) &&
                                (((r.state.combine >> 6) & 7u) == 1u);
        if (tex.raw_only && (copy || decal_1cyc) && !r.flip &&
            tex.width > 0 && tex.height > 0 && ((r.target.address & 3u) == 0)) {
#ifdef SC64_PROFILE
            const std::uint64_t tbg0 = sc64::ps2::prof::now_us();
#endif
            const bool skip_trans = alpha_cmp || alpha_cvg || do_blend;
            if (r.dsdx == 1024 && r.dtdy == 1024 && !filter) {
                const int s_base = floor_div(r.s, 32) - r.x0 / 4;
                const int t_base = floor_div(r.t, 32) - r.y0 / 4;
                if (tex.tile.format == 0 && tex.tile.size == 2 && ((tex.raw_addr & 3u) == 0)) {
                    for (int y = y0; y < y1; ++y) {
                        const std::uint64_t dst_row = r.target.address + std::uint64_t(y) * r.target.width * 2;
                        if (dst_row + std::uint64_t(x1) * 2 > ram_limit) continue;
                        int ty = (y + t_base) % int(tex.height);
                        if (ty < 0) ty += int(tex.height);
                        const std::uint64_t src_row = std::uint64_t(tex.raw_addr) + std::uint64_t(ty) * tex.width * 2;
                        if (src_row + std::uint64_t(tex.width) * 2 > ram_limit) continue;
                        auto* dst16 = reinterpret_cast<std::uint16_t*>(rdram.data() + dst_row);
                        const auto* src16 = reinterpret_cast<const std::uint16_t*>(rdram.data() + src_row);
                        const int tx0 = x0 + s_base;
                        if (tx0 >= 0 && tx0 + (x1 - x0) <= int(tex.width) && !skip_trans) {
                            for (int x = x0; x < x1; ++x) dst16[x ^ 1] = src16[(x + s_base) ^ 1];
                        } else {
                            for (int x = x0; x < x1; ++x) {
                                int tx = (x + s_base) % int(tex.width);
                                if (tx < 0) tx += int(tex.width);
                                const std::uint16_t raw = src16[tx ^ 1];
                                if (skip_trans && !(raw & 1u)) continue;
                                dst16[x ^ 1] = raw;
                            }
                        }
                    }
#ifdef SC64_PROFILE
                    ++st.rects_bg_fast; st.px_bg_fast += rect_px;
                    st.t_bg_fast_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tbg0);
#endif
                    continue;
                } else if (tex.tile.format == 2 && tex.tile.size == 1) {
                    std::uint16_t pal[256];
                    for (unsigned i = 0; i < 256; ++i) pal[i] = tex.get_palette(i);
                    for (int y = y0; y < y1; ++y) {
                        const std::uint64_t dst_row = r.target.address + std::uint64_t(y) * r.target.width * 2;
                        if (dst_row + std::uint64_t(x1) * 2 > ram_limit) continue;
                        int ty = (y + t_base) % int(tex.height);
                        if (ty < 0) ty += int(tex.height);
                        const std::uint64_t src_row = std::uint64_t(tex.raw_addr) + std::uint64_t(ty) * tex.width;
                        if (src_row + tex.width > ram_limit) continue;
                        auto* dst16 = reinterpret_cast<std::uint16_t*>(rdram.data() + dst_row);
                        for (int x = x0; x < x1; ++x) {
                            int tx = (x + s_base) % int(tex.width);
                            if (tx < 0) tx += int(tex.width);
                            const std::uint16_t raw = pal[rdram[(src_row + std::uint64_t(tx)) ^ 3u]];
                            if (skip_trans && !(raw & 1u)) continue;
                            dst16[x ^ 1] = raw;
                        }
                    }
#ifdef SC64_PROFILE
                    ++st.rects_bg_fast; st.px_bg_fast += rect_px;
                    st.t_bg_fast_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tbg0);
#endif
                    continue;
                }
            } else if (tex.tile.format == 2 && tex.tile.size == 1 && r.dsdx > 0 && r.dtdy > 0) {
                // Fast scaled CI8 + RGBA16 TLUT path (covers StarCraft 64 intro FMV 319x99 ds=512 dt=1024!)
                std::uint16_t pal[256];
                bool pal_all_opaque = true;
                for (unsigned i = 0; i < 256; ++i) {
                    pal[i] = tex.get_palette(i);
                    if (!(pal[i] & 1u)) pal_all_opaque = false;
                }
                const bool fast_opaque = !skip_trans || pal_all_opaque;
                const int s_step = r.dsdx >> 5;
                const int t_step = r.dtdy >> 5;
                const int s_start = r.s + int((std::int64_t(x0 - r.x0 / 4) * r.dsdx) >> 5);
                const int t_start = r.t + int((std::int64_t(y0 - r.y0 / 4) * r.dtdy) >> 5);
                const int max_w = int(tex.width);
                const int max_h = int(tex.height);
                for (int y = y0, t_cur = t_start; y < y1; ++y, t_cur += t_step) {
                    const std::uint64_t dst_row = r.target.address + std::uint64_t(y) * r.target.width * 2;
                    if (dst_row + std::uint64_t(x1) * 2 > ram_limit) continue;
                    int ty = t_cur >> 5;
                    if (ty < 0 || ty >= max_h) { ty = ((ty % max_h) + max_h) % max_h; }
                    const std::uint64_t src_row = std::uint64_t(tex.raw_addr) + std::uint64_t(ty) * tex.width;
                    if (src_row + tex.width > ram_limit) continue;
                    auto* dst16 = reinterpret_cast<std::uint16_t*>(rdram.data() + dst_row);
                    const int last_s = s_start + (x1 - x0 - 1) * 16;
                    const int last_tx = last_s >> 5;
                    const bool in_bounds_2x = (s_start >= 0) && (last_tx < max_w) && (((last_s & 16) == 0) || (last_tx + 1 < max_w));
                    if (filter && s_step == 16 && t_step == 32 && in_bounds_2x) {
                        int x = x0;
                        int s_cur = s_start;
                        if (((x & 1) == 0) && ((s_cur & 16) == 0)) {
                            auto* dst32 = reinterpret_cast<std::uint32_t*>(rdram.data() + dst_row);
                            int tx = s_cur >> 5;
                            if (((src_row & 3u) == 0) && ((tx & 3) == 0)) {
                                // Ultra-fast 4-byte word load -> 8 output pixels (4x 32-bit stores, zero XOR!)
                                const auto* src32 = reinterpret_cast<const std::uint32_t*>(rdram.data() + src_row);
                                std::uint32_t w_cur = src32[tx >> 2];
                                std::uint16_t c0 = pal[(w_cur >> 24) & 255u];
                                for (; x + 7 < x1 && tx + 4 < max_w; x += 8, tx += 4) {
                                    const std::uint16_t c1 = pal[(w_cur >> 16) & 255u];
                                    const std::uint16_t c2 = pal[(w_cur >> 8)  & 255u];
                                    const std::uint16_t c3 = pal[w_cur & 255u];
                                    w_cur = src32[(tx >> 2) + 1];
                                    const std::uint16_t c4 = pal[(w_cur >> 24) & 255u];
                                    if (fast_opaque || ((c0 & c1 & c2 & c3 & c4) & 1u)) {
                                        dst32[(x >> 1) + 0] = (std::uint32_t(c0) << 16) | ((((c0 & 0xF7BCu) >> 1) + ((c1 & 0xF7BCu) >> 1)) | 1u);
                                        dst32[(x >> 1) + 1] = (std::uint32_t(c1) << 16) | ((((c1 & 0xF7BCu) >> 1) + ((c2 & 0xF7BCu) >> 1)) | 1u);
                                        dst32[(x >> 1) + 2] = (std::uint32_t(c2) << 16) | ((((c2 & 0xF7BCu) >> 1) + ((c3 & 0xF7BCu) >> 1)) | 1u);
                                        dst32[(x >> 1) + 3] = (std::uint32_t(c3) << 16) | ((((c3 & 0xF7BCu) >> 1) + ((c4 & 0xF7BCu) >> 1)) | 1u);
                                    } else {
                                        const std::uint16_t cs[5] = {c0, c1, c2, c3, c4};
                                        for (int k = 0; k < 4; ++k) {
                                            const std::uint16_t a = cs[k], b = cs[k + 1];
                                            const std::uint16_t avg = static_cast<std::uint16_t>((((a & 0xF7BCu) >> 1) + ((b & 0xF7BCu) >> 1)) | 1u);
                                            if (a & 1u) dst16[(x + k * 2) ^ 1] = a;
                                            if ((a | b) & 1u) dst16[(x + k * 2 + 1) ^ 1] = avg;
                                        }
                                    }
                                    c0 = c4;
                                }
                                for (; x + 1 < x1 && tx + 1 < max_w; x += 2, ++tx) {
                                    const std::uint16_t c1 = pal[rdram[(src_row + std::uint64_t(tx + 1)) ^ 3u]];
                                    const std::uint16_t avg = static_cast<std::uint16_t>((((c0 & 0xF7BCu) >> 1) + ((c1 & 0xF7BCu) >> 1)) | 1u);
                                    if (fast_opaque || ((c0 & c1) & 1u)) {
                                        dst32[x >> 1] = (std::uint32_t(c0) << 16) | avg;
                                    } else {
                                        if (c0 & 1u) dst16[x ^ 1] = c0;
                                        if ((c0 | c1) & 1u) dst16[(x + 1) ^ 1] = avg;
                                    }
                                    c0 = c1;
                                }
                                if (x < x1 && (fast_opaque || (c0 & 1u))) dst16[x ^ 1] = c0;
                            } else {
                                std::uint16_t c0 = pal[rdram[(src_row + std::uint64_t(tx)) ^ 3u]];
                                for (; x + 1 < x1 && tx + 1 < max_w; x += 2, ++tx) {
                                    const std::uint16_t c1 = pal[rdram[(src_row + std::uint64_t(tx + 1)) ^ 3u]];
                                    const std::uint16_t avg = static_cast<std::uint16_t>((((c0 & 0xF7BCu) >> 1) + ((c1 & 0xF7BCu) >> 1)) | 1u);
                                    if (fast_opaque || ((c0 & 1u) && (c1 & 1u))) {
                                        dst32[x >> 1] = (std::uint32_t(c0) << 16) | avg;
                                    } else {
                                        if (c0 & 1u) dst16[x ^ 1] = c0;
                                        if ((c0 | c1) & 1u) dst16[(x + 1) ^ 1] = avg;
                                    }
                                    c0 = c1;
                                }
                                if (x < x1 && (fast_opaque || (c0 & 1u))) {
                                    dst16[x ^ 1] = c0;
                                }
                            }
                        } else {
                            for (; x < x1; ++x, s_cur += 16) {
                                const int tx = s_cur >> 5;
                                const std::uint16_t c0 = pal[rdram[(src_row + std::uint64_t(tx)) ^ 3u]];
                                if ((s_cur & 16) == 0) {
                                    if (skip_trans && !(c0 & 1u)) continue;
                                    dst16[x ^ 1] = c0;
                                } else {
                                    const std::uint16_t c1 = pal[rdram[(src_row + std::uint64_t(tx + 1)) ^ 3u]];
                                    if (skip_trans && !((c0 | c1) & 1u)) continue;
                                    dst16[x ^ 1] = static_cast<std::uint16_t>((((c0 & 0xF7BCu) >> 1) + ((c1 & 0xF7BCu) >> 1)) | 1u);
                                }
                            }
                        }
                    } else {
                        for (int x = x0, s_cur = s_start; x < x1; ++x, s_cur += s_step) {
                            int tx = s_cur >> 5;
                            if (tx < 0 || tx >= max_w) { tx = ((tx % max_w) + max_w) % max_w; }
                            const std::uint16_t raw = pal[rdram[(src_row + std::uint64_t(tx)) ^ 3u]];
                            if (skip_trans && !(raw & 1u)) continue;
                            dst16[x ^ 1] = raw;
                        }
                    }
                }
#ifdef SC64_PROFILE
                ++st.rects_bg_fast; st.px_bg_fast += rect_px;
                st.t_bg_fast_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tbg0);
#endif
                continue;
            } else if (tex.tile.format == 0 && tex.tile.size == 2 && r.dsdx > 0 && r.dtdy > 0 && ((tex.raw_addr & 3u) == 0)) {
                // Fast scaled RGBA16 path
                const int s_step = r.dsdx >> 5;
                const int t_step = r.dtdy >> 5;
                const int s_start = r.s + int((std::int64_t(x0 - r.x0 / 4) * r.dsdx) >> 5);
                const int t_start = r.t + int((std::int64_t(y0 - r.y0 / 4) * r.dtdy) >> 5);
                const int max_w = int(tex.width);
                const int max_h = int(tex.height);
                for (int y = y0, t_cur = t_start; y < y1; ++y, t_cur += t_step) {
                    const std::uint64_t dst_row = r.target.address + std::uint64_t(y) * r.target.width * 2;
                    if (dst_row + std::uint64_t(x1) * 2 > ram_limit) continue;
                    int ty = t_cur >> 5;
                    if (ty < 0 || ty >= max_h) { ty = ((ty % max_h) + max_h) % max_h; }
                    const std::uint64_t src_row = std::uint64_t(tex.raw_addr) + std::uint64_t(ty) * tex.width * 2;
                    if (src_row + std::uint64_t(tex.width) * 2 > ram_limit) continue;
                    auto* dst16 = reinterpret_cast<std::uint16_t*>(rdram.data() + dst_row);
                    const auto* src16 = reinterpret_cast<const std::uint16_t*>(rdram.data() + src_row);
                    for (int x = x0, s_cur = s_start; x < x1; ++x, s_cur += s_step) {
                        int tx = s_cur >> 5;
                        if (tx < 0 || tx >= max_w) { tx = ((tx % max_w) + max_w) % max_w; }
                        const std::uint16_t raw = src16[tx ^ 1];
                        if (skip_trans && !(raw & 1u)) continue;
                        dst16[x ^ 1] = raw;
                    }
                }
#ifdef SC64_PROFILE
                ++st.rects_bg_fast; st.px_bg_fast += rect_px;
                st.t_bg_fast_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tbg0);
#endif
                continue;
            }
        }

        // General fallback (handles scaling, filtering, blending, combiners, and TMEM tiles)
#ifdef SC64_PROFILE
        const std::uint64_t tfb0 = sc64::ps2::prof::now_us();
        ++st.rects_fallback;
        st.px_fallback += rect_px;
#endif
        auto sample_raw_or_buf = [&](int s, int t) -> Color {
            if (!tex.raw_only) return sample(tex, s, t, filter, copy);
            auto fetch_raw = [&](int ss, int tt) -> Color {
                int tx = floor_div(ss, 32), ty = floor_div(tt, 32);
                tx = (tx % int(tex.width) + int(tex.width)) % int(tex.width);
                ty = (ty % int(tex.height) + int(tex.height)) % int(tex.height);
                if (tex.tile.format == 0 && tex.tile.size == 2) {
                    const std::uint64_t a = std::uint64_t(tex.raw_addr) + (std::uint64_t(ty) * tex.width + std::uint64_t(tx)) * 2;
                    if (a + 2 > ram_limit) return Color{};
                    const std::uint16_t raw = (std::uint16_t(rdram[a ^ 3u]) << 8) | rdram[(a + 1) ^ 3u];
                    return rgba16(raw);
                } else {
                    const std::uint64_t a = std::uint64_t(tex.raw_addr) + std::uint64_t(ty) * tex.width + std::uint64_t(tx);
                    if (a >= ram_limit) return Color{};
                    return rgba16(tex.get_palette(rdram[a ^ 3u]));
                }
            };
            Color c = fetch_raw(s, t);
            if (!filter) return c;
            int fs = s - floor_div(s, 32) * 32, ft = t - floor_div(t, 32) * 32;
            Color a, b, d; int wa, wb, wd;
            if (fs + ft < 32) { a = c; b = fetch_raw(s + 32, t); d = fetch_raw(s, t + 32); wa = 32 - fs - ft; wb = fs; wd = ft; }
            else { a = fetch_raw(s + 32, t + 32); b = fetch_raw(s, t + 32); d = fetch_raw(s + 32, t); wa = fs + ft - 32; wb = 32 - fs; wd = 32 - ft; }
            return {(a.r * wa + b.r * wb + d.r * wd + 16) / 32,
                    (a.g * wa + b.g * wb + d.g * wd + 16) / 32,
                    (a.b * wa + b.b * wb + d.b * wd + 16) / 32,
                    (a.a * wa + b.a * wb + d.a * wd + 16) / 32};
        };

        for (int y = y0; y < y1; ++y) {
            const std::uint64_t row = r.target.address + std::uint64_t(y) * r.target.width * 2;
            const int dy = y - r.y0 / 4;
            for (int x = x0; x < x1; ++x) {
                const std::uint64_t a = row + std::uint64_t(x) * 2;
                if (a + 2 > ram_limit) continue;
                const int dx = x - r.x0 / 4;
                const int s = r.s + int((std::int64_t(r.flip ? dy : dx) * r.dsdx) >> 5);
                const int t = r.t + int((std::int64_t(r.flip ? dx : dy) * r.dtdy) >> 5);
                Color c = black_combine ? Color{} : sample_raw_or_buf(s, t);
                if (cycle == 0) c = combine(c, r.state);
                if (alpha_cvg && c.a < 32) continue;
                if (alpha_cmp) {
                    if (copy) {
                        if (!copy_alpha_bit(tex, r, c)) continue;
                    } else {
                        if (c.a < r.state.blend.a) continue;
                    }
                }
                if (cycle == 0) {
                    if (do_blend) {
                        const std::uint16_t raw_mem = (std::uint16_t(rdram[a ^ 3u]) << 8) | rdram[(a + 1) ^ 3u];
                        Color memory = rgba16(raw_mem);
                        memory.r &= 248; memory.g &= 248; memory.b &= 248;
                        c = blend(c, memory, r.state);
                    }
                    dither(c, dither_mode, x, y);
                    c.a = 255;
                }
                const std::uint16_t enc = encode_rgba16(c);
                rdram[a ^ 3u] = enc >> 8;
                rdram[(a + 1) ^ 3u] = enc & 255;
#ifdef SC64_PROFILE
                ++st.px_fallback_written;
#endif
            }
        }
#ifdef SC64_PROFILE
        st.t_fallback_us += static_cast<std::uint32_t>(sc64::ps2::prof::now_us() - tfb0);
#endif
    }
}
}
