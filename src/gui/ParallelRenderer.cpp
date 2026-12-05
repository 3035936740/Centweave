// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include "gui/PreparedText.h"
#include "gui/PreparedGeometry.h"
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
namespace cw::gui {
struct ParallelRenderer::Impl {
    std::thread::id owner=std::this_thread::get_id();std::vector<std::thread> threads;
    std::mutex mutex;std::condition_variable ready,done;
    bool stopping=false;std::uint64_t epoch=0;unsigned pending=0;
    Surface *surface=nullptr;std::span<const DrawList *const> layers;float scale=1;
    Rgba clearColor=0xff000000u;
    std::size_t firstLayer = 0, lastLayer = 0;
    bool clearRows = true;
    std::vector<PreparedText> textLayouts;
    std::vector<PreparedGeometry> geometryLayouts;
    std::size_t retainedTextBytes()const{
        std::size_t bytes=textLayouts.capacity()*sizeof(PreparedText)+geometryLayouts.capacity()*sizeof(PreparedGeometry);
        for(const auto &layout:textLayouts)bytes+=layout.runs.capacity()*sizeof(PreparedText::Run)+layout.glyphs.capacity()*sizeof(PreparedText::PositionedGlyph);
        for(const auto &layout:geometryLayouts)bytes+=layout.commands.capacity()*sizeof(PreparedGeometry::Command)+layout.points.capacity()*sizeof(Vec2);
        return bytes;
    }
    std::vector<std::exception_ptr> errors;std::size_t threshold;
    explicit Impl(unsigned count,std::size_t threshold):threshold(threshold){
        count=count?std::clamp(count,1u,4u):std::clamp(std::thread::hardware_concurrency()/2,1u,4u);
        if(count==1)return;errors.resize(count);threads.reserve(count);
        try{for(unsigned i=0;i<count;++i)threads.emplace_back([this,i,count]{
#ifdef _WIN32
            // The GUI waits for this job; do not put its dependencies below
            // ordinary background work. Audio priority is managed separately.
            SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_NORMAL);
#endif
            std::uint64_t seen=0;
            for(;;){std::unique_lock lock(mutex);ready.wait(lock,[&]{return stopping || epoch!=seen;});if(stopping)return;seen=epoch;lock.unlock();
                try{
                    if (clearRows) for (std::size_t row = i; row < std::size_t(surface->height); row += count)
                        std::fill_n(surface->pixels.data() + row * std::size_t(surface->width), surface->width, clearColor);
                    Renderer renderer(*surface,true,int(i),surface->height,true,int(count));
                    for (std::size_t layer = firstLayer; layer < lastLayer; ++layer)
                        renderer.render(*layers[layer], scale, &textLayouts[layer], &geometryLayouts[layer]);
                }
                catch(...){errors[i]=std::current_exception();}
                lock.lock();if(!--pending)done.notify_one();
            }
        });}catch(...){shutdown();throw;}
    }
    void shutdown(){ {std::lock_guard lock(mutex);stopping=true;}ready.notify_all();for(auto &thread:threads)if(thread.joinable())thread.join();}
    ~Impl(){shutdown();}
};
ParallelRenderer::ParallelRenderer(unsigned workers,std::size_t threshold):impl_(std::make_unique<Impl>(workers,threshold)){}
ParallelRenderer::~ParallelRenderer()=default;
unsigned ParallelRenderer::render(Surface &surface,std::span<const DrawList *const> layers,float scale,Rgba background){
    auto &p=*impl_;if(std::this_thread::get_id()!=p.owner)throw std::runtime_error("Raster submission requires GUI owner");
    Renderer renderer(surface);std::size_t commands=0;for(auto *list:layers)commands+=list->commands().size();
    if(p.threads.empty() || commands<p.threshold || surface.width<1 || surface.height<2 || !std::isfinite(scale) || scale<=0){renderer.clear(background);for(auto *list:layers)renderer.render(*list,scale);return 1;}
    struct Pins {std::vector<Font*> fonts;void release(){for(auto *font:fonts)font->endRasterPass();fonts.clear();}~Pins(){release();}} pins;
    for(auto *list:layers)if(list->font && std::find(pins.fonts.begin(),pins.fonts.end(),list->font)==pins.fonts.end()){pins.fonts.push_back(list->font);list->font->beginRasterPass();}
    auto serialFallback=[&]{
        // Cached per-layer capacities otherwise accumulate as different layers
        // grow on successive frames, even though each frame fits its payload cap.
        std::vector<PreparedText>().swap(p.textLayouts);
        std::vector<PreparedGeometry>().swap(p.geometryLayouts);
        pins.release();renderer.clear(background);for(auto *source:layers)renderer.render(*source,scale);return 1u;
    };
    constexpr std::size_t layoutLimit=16*1024*1024;std::size_t layoutBytes=0;
    constexpr std::size_t retainedLimit=32*1024*1024;
    if(layers.size()>retainedLimit/(sizeof(PreparedText)+sizeof(PreparedGeometry)))return serialFallback();
    p.textLayouts.resize(layers.size());
    p.geometryLayouts.resize(layers.size());
    if(p.retainedTextBytes()>retainedLimit){
        std::vector<PreparedText>().swap(p.textLayouts);p.textLayouts.resize(layers.size());
        std::vector<PreparedGeometry>().swap(p.geometryLayouts);p.geometryLayouts.resize(layers.size());
    }
    for(std::size_t layer=0;layer<layers.size();++layer){
        const auto *list=layers[layer];auto &layout=p.textLayouts[layer];layout.glyphs.clear();
        auto &geometry=p.geometryLayouts[layer];geometry.scale=scale;
        if(list->commands().size()>(layoutLimit-layoutBytes)/sizeof(PreparedGeometry::Command))return serialFallback();
        layoutBytes+=list->commands().size()*sizeof(PreparedGeometry::Command);
        if(list->points().size()>(layoutLimit-layoutBytes)/sizeof(Vec2))return serialFallback();
        layoutBytes+=list->points().size()*sizeof(Vec2);
        geometry.commands.resize(list->commands().size());geometry.points.resize(list->points().size());
        for(std::size_t i=0;i<list->points().size();++i){const auto point=list->points()[i];geometry.points[i]={point.x*scale,point.y*scale};}
        for(std::size_t i=0;i<list->commands().size();++i){
            geometry.commands[i]={scaleDrawCommand(list->commands()[i],scale),i+1<list->commands().size() && canFuseRoundCommands(list->commands()[i],list->commands()[i+1])};
        }
        if(list->commands().size()>(layoutLimit-layoutBytes)/sizeof(PreparedText::Run))return serialFallback();
        layoutBytes+=list->commands().size()*sizeof(PreparedText::Run);layout.runs.resize(list->commands().size());
        if(!list->font)continue;
        for(std::size_t commandIndex=0;commandIndex<list->commands().size();++commandIndex){
            const auto &command=list->commands()[commandIndex];if(command.type!=DrawCmd::Text)continue;
            auto &run=layout.runs[commandIndex];run={layout.glyphs.size(),0};
            const Rect clip{command.clip.x*scale,command.clip.y*scale,command.clip.w*scale,command.clip.h*scale};
            const int left=std::max(0,int(std::lround(clip.x))),right=std::min(surface.width,int(std::lround(clip.right())));
            const int top=std::max(0,int(std::lround(clip.y))),bottom=std::min(surface.height,int(std::lround(clip.bottom())));
            if(left>=right || top>=bottom)continue;
            const int size=int(std::clamp(std::round(command.fontSize*scale),1.f,4095.f));float pen=command.p0*scale;
            const int baseline=int(std::lround(command.p1*scale));
            const auto bearing=list->font->minimumRasterBearing(size);
            const float limit=command.p2>=0?pen+command.p2*scale:1e9f;
            const auto text=std::string_view(list->textData()).substr(command.offset,command.count);
            for(std::size_t i=0;i<text.size();){
                if(std::floor(pen)+bearing>=right)break;
                const auto cp=decodeUtf8(text,i);if(cp=='\n')break;
                const auto floorPen=std::floor(pen);
                const auto &glyph=list->font->glyph(cp,size,int((pen-floorPen)*4)&3);
                if(list->font->cacheBytes()>8*1024*1024)return serialFallback();
                if(pen+glyph.advance>limit+.5f)break;
                const int x=int(floorPen)+glyph.x0,y=baseline+glyph.y0;
                if(glyph.w && glyph.h && x<right && x+int(glyph.w)>left && y<bottom && y+int(glyph.h)>top){
                    if(sizeof(PreparedText::PositionedGlyph)>layoutLimit-layoutBytes)return serialFallback();
                    layoutBytes+=sizeof(PreparedText::PositionedGlyph);
                    layout.glyphs.push_back({glyph,x,y});++run.count;
                }
                pen+=glyph.advance;
            }
        }
    }
    if(p.retainedTextBytes()>retainedLimit)return serialFallback();
    std::unique_lock lock(p.mutex);
    p.surface = &surface;
    p.layers = layers;
    p.scale = scale;
    p.clearColor = 0xff000000u | background;
    const auto drawLayers = [&](std::size_t first, std::size_t last, bool clear) {
        if (first == last && !clear) return;
        p.firstLayer = first;
        p.lastLayer = last;
        p.clearRows = clear;
        std::fill(p.errors.begin(), p.errors.end(), nullptr);
        p.pending = unsigned(p.threads.size());
        ++p.epoch;
        p.ready.notify_all();
        p.done.wait(lock, [&]{return !p.pending;});
        for (const auto &error : p.errors) if (error) std::rethrow_exception(error);
    };

    // Backdrop samples cross worker row boundaries, so finish lower layers
    // before the owner blurs the composited pixels under each glass layer.
    std::size_t first = 0;
    bool clear = true;
    for (std::size_t layer = 0; layer < layers.size(); ++layer) {
        const auto &effect = layers[layer]->backdrop();
        if (!effect) continue;
        drawLayers(first, layer, clear);
        renderer.blurBackdrop(effect, scale);
        first = layer;
        clear = false;
    }
    drawLayers(first, layers.size(), clear);
    return unsigned(p.threads.size());
}
}
