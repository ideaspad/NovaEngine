#include "glyph_atlas.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace nova::ui {

namespace {

[[nodiscard]] constexpr bool IsWebZeroWidthControl(uint32_t cp) noexcept {
    return cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu || cp == 0x2060u ||
           (cp >= 0x202Au && cp <= 0x202Eu) || (cp >= 0x2066u && cp <= 0x2069u);
}

[[nodiscard]] uint16_t ClampWebPixelSize(uint16_t sizePx) noexcept {
    if (sizePx < 8u) {
        return 8u;
    }
    if (sizePx > kMaxGlyphPixelSize) {
        return kMaxGlyphPixelSize;
    }
    return sizePx;
}

[[nodiscard]] float ClampWebScale(float scale) noexcept {
    if (!isfinite(scale) || !(scale >= 0.25f)) {
        return 1.0f;
    }
    if (scale > 4.0f) {
        return 4.0f;
    }
    return scale;
}

[[nodiscard]] int32_t RoundToInt32Web(float v) noexcept {
    if (!isfinite(v)) {
        return 0;
    }
    if (v >= 2147483520.0f) {
        return 2147483520;
    }
    if (v <= -2147483520.0f) {
        return -2147483520;
    }
    return static_cast<int32_t>(floorf(v + 0.5f));
}

[[nodiscard]] bool HasControlChars(StringView s) noexcept {
    for (size_t i = 0u; i < s.Size(); ++i) {
        const uint8_t c = static_cast<uint8_t>(s.Data()[i]);
        if (c < 0x20u || c == 0x7Fu) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool StartsWithAsciiInsensitive(StringView s, StringView prefix) noexcept {
    if (s.Size() < prefix.Size()) {
        return false;
    }
    for (size_t i = 0u; i < prefix.Size(); ++i) {
        char a = s.Data()[i];
        char b = prefix.Data()[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsSafeWebFontUrl(StringView url) noexcept {
    if (url.IsEmpty() || url.Size() > 2048u || HasControlChars(url)) {
        return false;
    }
    // Check whether a URI scheme precedes any '/' or '?' or '#'.
    size_t colonPos = url.Size();
    for (size_t i = 0u; i < url.Size(); ++i) {
        const char c = url.Data()[i];
        if (c == '/' || c == '?' || c == '#') {
            break;
        }
        if (c == ':') {
            colonPos = i;
            break;
        }
    }
    if (colonPos == url.Size()) {
        // Relative URL path (no scheme): reject protocol-relative "//..." and path traversal "..".
        if (url.Size() >= 2u && url.Data()[0] == '/' && url.Data()[1] == '/') {
            return false;
        }
        return true;
    }
    return StartsWithAsciiInsensitive(url, StringView("https://")) ||
           StartsWithAsciiInsensitive(url, StringView("http://")) ||
           StartsWithAsciiInsensitive(url, StringView("blob:")) ||
           StartsWithAsciiInsensitive(url, StringView("data:font/"));
}

uint32_t g_syncWebFontGen = 0u;

[[nodiscard]] uint32_t ComputeWebFontId(StringView family, uint16_t weight) noexcept {
    const uint32_t familyHash =
        family.IsEmpty() ? 2u : static_cast<uint32_t>(Hash64(family.Data(), family.Size(), UINT64_C(0x57454246)));
    return (familyHash ^ (static_cast<uint32_t>(weight) << 16u)) | 1u;
}

#if defined(__EMSCRIPTEN__)

EM_JS(int, NovaWebCanvasIsAvailableJs, (), {
try{var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;
if(!st){var D="'Microsoft YaHei','PingFang SC','Noto Sans CJK SC','Hiragino Sans GB','Heiti SC','Malgun Gothic','Noto Sans KR','Yu Gothic UI','Segoe UI Emoji',sans-serif";
st={canvas:null,ctx:null,decoder:typeof TextDecoder!=="undefined"?new TextDecoder("utf-8",{fatal:true,ignoreBOM:true}):null,
familyCssCache:Object.create(null),fontLoadGen:0,registeredFonts:Object.create(null),
dec:function(p,n){if(!p||n<=0)return "";var s=typeof SharedArrayBuffer!=="undefined"&&HEAPU8.buffer instanceof SharedArrayBuffer;
var v=s?new Uint8Array(HEAPU8.buffer,p,n).slice():HEAPU8.subarray(p,p+n);if(st.decoder)return st.decoder.decode(v);
for(var o="",i=0;i<v.length;++i)o+=String.fromCharCode(v[i]);return o;},
cln:function(s,u){for(var o="",i=0;i<s.length;++i){var c=s.charCodeAt(i);if(c>=32&&c!==34&&c!==39&&c!==92&&(u?(c!==40&&c!==41):c!==59))o+=s.charAt(i);}return o.trim();},
css:function(p,n){var f=st.dec(p,n),c=st.familyCssCache[f];if(!c){c=D;if(f&&(st.registeredFonts[f]||(f!=="NovaCJK"&&f!=="NovaSans"))){var k=st.cln(f,0);if(k)c="'"+k+"',"+D;}st.familyCssCache[f]=c;}return c;},
fnt:function(p,n,px,w,sy){return(sy?"italic ":"")+(w>0?Math.max(100,Math.min(900,w)):400)+" "+px+"px "+st.css(p,n);},
reg:function(fp,fl,src,w,sy){if(typeof FontFace==="undefined")return 0;var fs=typeof document!=="undefined"&&document.fonts?document.fonts:(typeof self!=="undefined"&&self.fonts?self.fonts:null);
if(!fs||typeof fs.add!=="function")return 0;var f=st.cln(st.dec(fp,fl),0);if(!f)return 0;
var fa=new FontFace(f,src,{weight:String(w>0?Math.max(100,Math.min(900,w)):400),style:sy?"italic":"normal"});
fs.add(fa);st.registeredFonts[f]=true;st.familyCssCache=Object.create(null);st.fontLoadGen=((st.fontLoadGen||0)+1)|0;
var pr=fa.load();if(pr&&typeof pr.then==="function")pr.then(function(){st.familyCssCache=Object.create(null);st.fontLoadGen=((st.fontLoadGen||0)+1)|0;},function(){});return 1;}};
g.__novaWebCanvasGlyphState=st;}
if(st.ctx)return 1;
var cv=typeof OffscreenCanvas!=="undefined"?new OffscreenCanvas(64,64):(typeof document!=="undefined"&&typeof document.createElement==="function"?document.createElement("canvas"):null);
if(!cv||typeof cv.getContext!=="function")return 0;if(cv.width!==64)cv.width=64;if(cv.height!==64)cv.height=64;
var cx=cv.getContext("2d",{willReadFrequently:true});
if(!cx||typeof cx.measureText!=="function"||typeof cx.fillText!=="function"||typeof cx.getImageData!=="function")return 0;
st.canvas=cv;st.ctx=cx;return 1;}catch(e){return 0;}
});

EM_JS(int, NovaWebCanvasGetFontLoadGenJs, (), {
var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;
return st&&st.fontLoadGen?st.fontLoadGen|0:0;
});

EM_JS(int, NovaWebCanvasRegisterFontFaceJs,
      (const char* familyPtr, int familyLen, const uint8_t* dataPtr, int dataLen, int weight, int style), {
try{if(!familyPtr||familyLen<=0||!dataPtr||dataLen<=0)return 0;
var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;if(!st)return 0;
var cp=new Uint8Array(dataLen);cp.set(HEAPU8.subarray(dataPtr,dataPtr+dataLen));
return st.reg(familyPtr,familyLen,cp.buffer,weight,style);}catch(e){return 0;}
});

EM_JS(int, NovaWebCanvasRegisterFontFaceUrlJs,
      (const char* familyPtr, int familyLen, const char* urlPtr, int urlLen, int weight, int style), {
try{if(!familyPtr||familyLen<=0||!urlPtr||urlLen<=0)return 0;
var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;if(!st)return 0;
var u=st.cln(st.dec(urlPtr,urlLen),1);if(!u)return 0;
return st.reg(familyPtr,familyLen,"url('"+u+"')",weight,style);}catch(e){return 0;}
});

EM_JS(int, NovaWebCanvasMeasureFaceMetricsJs,
      (const char* familyPtr, int familyLen, int scaledPx, int weight, int style, float* outMetrics), {
try{var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;if(!st||!st.ctx)return 0;
var cx=st.ctx;if("letterSpacing" in cx)cx.letterSpacing="0px";
cx.font=st.fnt(familyPtr,familyLen,scaledPx,weight,style);cx.textBaseline="alphabetic";cx.textAlign="left";
var s=cx.measureText("\u4e2dHg"),a=s.fontBoundingBoxAscent>0?s.fontBoundingBoxAscent:(s.actualBoundingBoxAscent>0?s.actualBoundingBoxAscent:scaledPx*0.8);
var d=s.fontBoundingBoxDescent>0?s.fontBoundingBoxDescent:(s.actualBoundingBoxDescent>0?s.actualBoundingBoxDescent:scaledPx*0.2);
var xs=cx.measureText("x"),xh=xs.actualBoundingBoxAscent>0?xs.actualBoundingBoxAscent:scaledPx*0.55;
if(!(a>=1))a=scaledPx*0.8;if(!(d>=1))d=Math.max(1,scaledPx*0.2);
var b=outMetrics>>2;HEAPF32[b]=a;HEAPF32[b+1]=d;HEAPF32[b+2]=Math.max(a+d,scaledPx*1.2);HEAPF32[b+3]=xh;return 1;}catch(e){return 0;}
});

EM_JS(int, NovaWebCanvasRasterizeGlyphJs,
      (const char* familyPtr, int familyLen, uint32_t codepoint, int scaledPx, int weight, int style,
       uint8_t* outPixels, int outCapacity, int32_t* outMetrics, const char* runPtr, int runLen, int rtl, int spacingPx), {
try{if(codepoint===0||codepoint>0x10FFFF||(codepoint>=0xD800&&codepoint<=0xDFFF))return 0;
var mb=outMetrics>>2;
if(codepoint===10||codepoint===13||codepoint===0x061C||codepoint===0x200B||codepoint===0x200C||codepoint===0x200D||codepoint===0x200E||codepoint===0x200F||(codepoint>=0x202A&&codepoint<=0x202E)||codepoint===0x2060||(codepoint>=0x2066&&codepoint<=0x2069)||codepoint===0xFEFF){
HEAP32[mb]=0;HEAP32[mb+1]=0;HEAP32[mb+2]=0;HEAP32[mb+3]=0;HEAP32[mb+4]=0;return 2;}
var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;if(!st||!st.ctx)return -1;
var cx=st.ctx,fs=st.fnt(familyPtr,familyLen,scaledPx,weight,style);
cx.font=fs;cx.textBaseline="alphabetic";cx.textAlign="left";cx.fillStyle="#ffffff";
if(runLen&&(!st.decoder||!("direction" in cx)))return -1;
function applySpacing(){
if(!("letterSpacing" in cx))return !spacingPx;
if(spacingPx||cx.letterSpacing!=="0px")cx.letterSpacing=spacingPx+"px";
return cx.letterSpacing===spacingPx+"px";}
if(!applySpacing())return -1;
cx.direction=rtl?"rtl":"ltr";
var ch=runLen?st.dec(runPtr,runLen):String.fromCodePoint(codepoint),m=cx.measureText(ch),adv=Math.max(1,Math.round(m.width||0));
if(codepoint===32||codepoint===0x3000||codepoint===160||codepoint===0x2007||codepoint===0x202F||codepoint===9){
HEAP32[mb]=adv;HEAP32[mb+1]=0;HEAP32[mb+2]=0;HEAP32[mb+3]=0;HEAP32[mb+4]=0;return 2;}
if(runLen){
var blank=true;
for(var j=0;j<ch.length;++j){var u=ch.charCodeAt(j);
if(u!==9&&u!==32&&u!==160&&u!==0x061c&&u!==0x2060&&u!==0x3000&&u!==0xfeff&&!(u>=0x2000&&u<=0x200f)&&
!(u>=0x202a&&u<=0x202f)&&!(u>=0x2066&&u<=0x2069)){blank=false;break;}}
if(blank){HEAP32[mb]=Math.round(m.width||0);return 2;}
if(spacingPx&&!(Math.round(m.width)>0))return -1;}
var pad=Math.max(6,Math.ceil(scaledPx*0.35)),dx=Math.ceil(Math.max(m.actualBoundingBoxLeft||0,0))+pad;
var dy=Math.ceil(Math.max(m.actualBoundingBoxAscent||0,m.fontBoundingBoxAscent||0,scaledPx))+pad;
var rw=Math.min(1024,Math.max(8,dx+Math.ceil(Math.max(m.actualBoundingBoxRight||0,m.width||0,scaledPx))+pad));
var rh=Math.min(1024,Math.max(8,dy+Math.ceil(Math.max(m.actualBoundingBoxDescent||0,m.fontBoundingBoxDescent||0,Math.ceil(scaledPx*0.4)))+pad));
if(runLen){
rw=dx+Math.ceil(Math.max(m.actualBoundingBoxRight||0,m.width||0,scaledPx))+pad;
rh=dy+Math.ceil(Math.max(m.actualBoundingBoxDescent||0,scaledPx))+pad;
if(rw>4608||rh>4608)return -1;}
if(st.canvas.width<rw||st.canvas.height<rh){st.canvas.width=Math.max(st.canvas.width,rw);st.canvas.height=Math.max(st.canvas.height,rh);
cx.font=fs;cx.textBaseline="alphabetic";cx.textAlign="left";cx.fillStyle="#ffffff";if(!applySpacing())return -1;}
cx.direction=rtl?"rtl":"ltr";cx.clearRect(0,0,rw,rh);cx.fillText(ch,dx,dy);var im=cx.getImageData(0,0,rw,rh).data;
var x0=rw,y0=rh,x1=-1,y1=-1;
for(var py=0;py<rh;++py){var ro=py*rw*4;for(var px=0;px<rw;++px){if(im[ro+px*4+3]!==0){if(px<x0)x0=px;if(px>x1)x1=px;if(py<y0)y0=py;if(py>y1)y1=py;}}}
if(x1<x0||y1<y0)return 0;
// Canvas exposes neither font fallback IDs nor glyph indices. On a cache miss,
// check suspected tofu against the complete shaped run, replacing just one
// suspect with the unassigned U+0378. Never publish the probe as visible ink.
if(runLen||codepoint>127){
var mark=String.fromCodePoint(0x378),box=cx.measureText(mark);
for(var at=0;at<ch.length;){
var c=ch.codePointAt(at),start=at;at+=c>65535?2:1;
if(c<128)continue;
if((c&65535)>=65534||(c>=0xfdd0&&c<=0xfdef))return 0;
var cm=cx.measureText(String.fromCodePoint(c));
if(cm.width!==box.width||cm.actualBoundingBoxRight!==box.actualBoundingBoxRight||
cm.actualBoundingBoxAscent!==box.actualBoundingBoxAscent)continue;
var replaced=ch.slice(0,start)+mark+ch.slice(at);
if(cx.measureText(replaced).width!==m.width)continue;
cx.clearRect(0,0,rw,rh);cx.fillText(replaced,dx,dy);
var probe=cx.getImageData(0,0,rw,rh).data,same=true;
for(var i=3;i<im.length;i+=4)if(im[i]!==probe[i]){same=false;break;}
if(same)return 0;
}
}
var bw=x1-x0+1,bh=y1-y0+1;
if(spacingPx&&(bw>4094||bh>4094))return -1;
HEAP32[mb]=adv;HEAP32[mb+1]=bw;HEAP32[mb+2]=bh;HEAP32[mb+3]=x0-dx;HEAP32[mb+4]=dy-y0;
if(bw*bh>outCapacity)return -2;
for(var r=0;r<bh;++r){var sr=(y0+r)*rw+x0,dr=outPixels+r*bw;for(var c=0;c<bw;++c)HEAPU8[dr+c]=im[(sr+c)*4+3];}
return 1;}catch(e){return -1;}
});

#endif // defined(__EMSCRIPTEN__)

} // namespace

bool IsWebCanvasGlyphAvailable() noexcept {
#if defined(__EMSCRIPTEN__)
    return NovaWebCanvasIsAvailableJs() != 0;
#else
    return false;
#endif
}

bool RegisterWebFontFace(StringView family, Span<const uint8_t> fontBytes, uint16_t weight, uint8_t style) noexcept {
    if (family.IsEmpty() || family.Size() > 256u || HasControlChars(family) || fontBytes.IsEmpty() ||
        fontBytes.Size() > static_cast<size_t>(INT32_MAX)) {
        return false;
    }
#if defined(__EMSCRIPTEN__)
    (void)NovaWebCanvasIsAvailableJs();
    const bool ok = NovaWebCanvasRegisterFontFaceJs(family.Data(), static_cast<int>(family.Size()), fontBytes.Data(),
                                                    static_cast<int>(fontBytes.Size()), static_cast<int>(weight),
                                                    static_cast<int>(style)) != 0;
    if (ok) {
        ++g_syncWebFontGen;
    }
    return ok;
#else
    (void)weight;
    (void)style;
    return false;
#endif
}

bool RegisterWebFontFaceFromUrl(StringView family, StringView url, uint16_t weight, uint8_t style) noexcept {
    if (family.IsEmpty() || family.Size() > 256u || HasControlChars(family) || !IsSafeWebFontUrl(url)) {
        return false;
    }
#if defined(__EMSCRIPTEN__)
    (void)NovaWebCanvasIsAvailableJs();
    const bool ok = NovaWebCanvasRegisterFontFaceUrlJs(family.Data(), static_cast<int>(family.Size()), url.Data(),
                                                       static_cast<int>(url.Size()), static_cast<int>(weight),
                                                       static_cast<int>(style)) != 0;
    if (ok) {
        ++g_syncWebFontGen;
    }
    return ok;
#else
    (void)weight;
    (void)style;
    return false;
#endif
}

uint32_t GetWebFontLoadGeneration() noexcept {
#if defined(__EMSCRIPTEN__)
    const uint32_t jsGen = static_cast<uint32_t>(NovaWebCanvasGetFontLoadGenJs());
    if (jsGen != g_syncWebFontGen) {
        g_syncWebFontGen = jsGen;
    }
    return jsGen;
#else
    return g_syncWebFontGen;
#endif
}

bool WebCanvasHostRasterizeCallback(void* userData, const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                    RasterizedGlyphInfo& outInfo) noexcept {
    (void)userData;
    outInfo = RasterizedGlyphInfo{};
    const uint16_t clampedPx = ClampWebPixelSize(request.pixelSize);
    const float effectiveScale = ClampWebScale(request.scale);
    const int32_t scaledPx = RoundToInt32Web(static_cast<float>(clampedPx) * effectiveScale);
    outInfo.actualScale = effectiveScale;
    outInfo.actualFontId = ComputeWebFontId(request.family, request.weight);

    const uint32_t cp = request.runUtf8.IsEmpty() ? request.codepoint : 0xFFFCu;
    if (!request.IsValidRunSpacing() || request.runUtf8.Size() > 4096u || (!request.runUtf8.IsEmpty() &&
        (!request.runUtf8.Data() || !ValidateUtf8(request.runUtf8.Data(), request.runUtf8.Size()).IsValid()))) {
        outInfo.hostFailed = true;
        return false;
    }
    if (cp == 0u || cp > 0x10FFFFu ||
        (cp >= 0xD800u && cp <= 0xDFFFu)) {
        outInfo.found = false;
        outInfo.hostFailed = false;
        return false;
    }

    // Handle zero-width control/whitespace/BiDi/WordJoiner codepoints directly without any EM_JS call.
    if (request.runUtf8.IsEmpty() && (IsZeroWidthWhitespace(cp) || IsWebZeroWidthControl(cp))) {
        outInfo.advancePx = 0;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        outInfo.isWhitespace = true;
        outInfo.found = true;
        outInfo.hostFailed = false;
        return true;
    }

#if defined(__EMSCRIPTEN__)
    if (scaledPx < 1 || scaledPx > 512 || request.family.Size() > static_cast<size_t>(INT32_MAX)) {
        outInfo.found = false;
        outInfo.hostFailed = true;
        return false;
    }
    int32_t metrics[5]{};
    const int32_t cap = outR8Pixels.Size() > static_cast<size_t>(INT32_MAX)
                            ? INT32_MAX
                            : static_cast<int32_t>(outR8Pixels.Size());
    const int status = NovaWebCanvasRasterizeGlyphJs(
        request.family.Data(), static_cast<int>(request.family.Size()), cp, scaledPx,
        static_cast<int>(request.weight), static_cast<int>(request.style), outR8Pixels.Data(), cap, metrics,
        request.runUtf8.Data(), static_cast<int>(request.runUtf8.Size()), request.runRtl ? 1 : 0, request.letterSpacingPx);
    if (status == 1 || status == 2) outInfo.appliedLetterSpacingPx = request.letterSpacingPx;
    if (status == 2) {
        outInfo.advancePx = metrics[0] >= 0 ? metrics[0] : 0;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        outInfo.isWhitespace = true;
        outInfo.found = true;
        outInfo.hostFailed = false;
        return true;
    }
    if (status == 1) {
        outInfo.advancePx = metrics[0] > 0 ? metrics[0] : 1;
        outInfo.bitmapWidth = metrics[1];
        outInfo.bitmapHeight = metrics[2];
        outInfo.bearingX = metrics[3];
        outInfo.bearingY = metrics[4];
        outInfo.isWhitespace = false;
        outInfo.found = true;
        outInfo.hostFailed = false;
        return true;
    }
    if (status == -2) {
        // Report required tight bitmap dimensions so DynamicGlyphAtlas can grow m_scratchPixels and retry.
        outInfo.bitmapWidth = metrics[1];
        outInfo.bitmapHeight = metrics[2];
    }
    outInfo.found = false;
    outInfo.hostFailed = (status < 0);
    return false;
#else
    (void)scaledPx;
    (void)outR8Pixels;
    outInfo.found = false;
    outInfo.hostFailed = true;
    return false;
#endif
}

bool AttachWebCanvasGlyphCallback(CanvasGlyphRasterizer& rasterizer) noexcept {
    if (!IsWebCanvasGlyphAvailable()) {
        rasterizer.SetHostCallback(nullptr, nullptr);
        return false;
    }
    rasterizer.SetHostCallback(&WebCanvasHostRasterizeCallback, nullptr);
    return true;
}

WebCanvasGlyphRasterizer::WebCanvasGlyphRasterizer(float canvasScale) noexcept
    : m_inner(GlyphRasterizerBackend::WebCanvasAdapter, canvasScale) {
    m_hostAttached = AttachWebCanvasGlyphCallback(m_inner);
}

GlyphRasterizerBackend WebCanvasGlyphRasterizer::BackendKind() const noexcept { return m_inner.BackendKind(); }

FontFaceMetrics WebCanvasGlyphRasterizer::QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                           float scale) const noexcept {
    // Pure-C++ generation check on synchronous font registrations (zero EM_JS on cache hits).
    // Async FontFace.load() completion is polled once per frame via SyncAsyncWebFontGeneration().
    if (g_syncWebFontGen != m_cachedFontGeneration) {
        for (size_t i = 0u; i < kFaceMetricsCacheCapacity; ++i) {
            m_metricsCache[i].valid = false;
        }
        m_metricsCacheCursor = 0u;
        m_cachedFontGeneration = g_syncWebFontGen;
    }

    const uint16_t clampedPx = ClampWebPixelSize(pixelSize);
    const float effectiveScale = ClampWebScale(scale > 0.0f ? (scale * m_inner.CanvasScale()) : m_inner.CanvasScale());
    const uint16_t scaleMilli = static_cast<uint16_t>(RoundToInt32Web(effectiveScale * 1000.0f));
    const uint32_t familyHash = ComputeWebFontId(family, weight);

    for (size_t i = 0u; i < kFaceMetricsCacheCapacity; ++i) {
        const CachedMetricsEntry& e = m_metricsCache[i];
        if (e.valid && e.familyHash == familyHash && e.pixelSize == clampedPx && e.weight == weight &&
            e.scaleMilli == scaleMilli) {
            return e.metrics;
        }
    }

    FontFaceMetrics metrics = m_inner.QueryFaceMetrics(family, pixelSize, weight, scale);
    metrics.actualFontId = familyHash;
#if defined(__EMSCRIPTEN__)
    if (m_hostAttached) {
        const int32_t scaledPx = RoundToInt32Web(static_cast<float>(metrics.pixelSize) * metrics.scale);
        float measured[4]{};
        if (scaledPx >= 1 && scaledPx <= 512 && family.Size() <= static_cast<size_t>(INT32_MAX)) {
            ++m_metricsJsCalls;
            if (NovaWebCanvasMeasureFaceMetricsJs(family.Data(), static_cast<int>(family.Size()), scaledPx,
                                                  static_cast<int>(weight), 0, measured) != 0) {
                metrics.ascent = measured[0];
                metrics.descent = measured[1];
                metrics.lineSpacing = measured[2];
                metrics.xHeight = measured[3];
                metrics.underlinePosition = metrics.descent * 0.5f;
                metrics.underlineThickness = metrics.scale;
            }
        }
    }
#endif
    CachedMetricsEntry& slot = m_metricsCache[m_metricsCacheCursor];
    m_metricsCacheCursor = (m_metricsCacheCursor + 1u) % static_cast<uint32_t>(kFaceMetricsCacheCapacity);
    slot.valid = true;
    slot.familyHash = familyHash;
    slot.pixelSize = clampedPx;
    slot.weight = weight;
    slot.scaleMilli = scaleMilli;
    slot.metrics = metrics;
    return metrics;
}

void WebCanvasGlyphRasterizer::SyncAsyncWebFontGeneration() noexcept {
    const uint32_t jsGen = GetWebFontLoadGeneration();
    if (jsGen != g_syncWebFontGen) {
        g_syncWebFontGen = jsGen;
        ClearMetricsCache();
        m_cachedFontGeneration = jsGen;
    }
}

bool WebCanvasGlyphRasterizer::RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                              RasterizedGlyphInfo& outInfo) noexcept {
    return m_inner.RasterizeGlyph(request, outR8Pixels, outInfo);
}

void WebCanvasGlyphRasterizer::SetCanvasScale(float scale) noexcept {
    const float prev = m_inner.CanvasScale();
    m_inner.SetCanvasScale(scale);
    if (fabsf(m_inner.CanvasScale() - prev) > 1e-4f) {
        ClearMetricsCache();
    }
}

float WebCanvasGlyphRasterizer::CanvasScale() const noexcept { return m_inner.CanvasScale(); }

bool WebCanvasGlyphRasterizer::IsHostAvailable() const noexcept { return m_hostAttached; }

uint64_t WebCanvasGlyphRasterizer::HostCallCount() const noexcept { return m_inner.HostCallCount(); }

void WebCanvasGlyphRasterizer::ClearMetricsCache() noexcept {
    for (size_t i = 0u; i < kFaceMetricsCacheCapacity; ++i) {
        m_metricsCache[i].valid = false;
    }
    m_metricsCacheCursor = 0u;
}

#if defined(__EMSCRIPTEN__)

EM_JS(int, NovaWebCanvasProbeTextMetricsCapsJs, (), {
try{var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;
if(!st||!st.ctx)return 0;
var m=st.ctx.measureText("a");
var mask=1;
if(m&&typeof m.getIndexFromOffset==="function")mask|=2;
if(m&&typeof m.getTextClusters==="function")mask|=4;
if(m&&typeof m.getSelectionRects==="function")mask|=8;
return mask;}catch(e){return 0;}
});

EM_JS(int, NovaWebCanvasMeasureLineClustersJs,
      (const char* familyPtr, int familyLen, int scaledPx, int weight, int style, int rtl,
       const char* linePtr, int lineLen, const uint32_t* byteEndsPtr, int clusterCount,
       float* outLeadingX, float* outTrailingX), {
try{if(!linePtr||lineLen<=0||!byteEndsPtr||clusterCount<=0||!outLeadingX||!outTrailingX)return 0;
var g=typeof globalThis!=="undefined"?globalThis:self,st=g.__novaWebCanvasGlyphState;if(!st||!st.ctx)return 0;
var cx=st.ctx;
cx.font=st.fnt(familyPtr,familyLen,scaledPx,weight,style);
cx.textBaseline="alphabetic";cx.textAlign="left";
if("letterSpacing" in cx)cx.letterSpacing="0px";
cx.direction=rtl?"rtl":"ltr";
var fullStr=st.dec(linePtr,lineLen);
var fullMetrics=cx.measureText(fullStr);
var totalW=Number.isFinite(fullMetrics.width)&&fullMetrics.width>0?fullMetrics.width:0;
var lb=outLeadingX>>2,tb=outTrailingX>>2,eb=byteEndsPtr>>2;
// Compute UTF-16 code-unit end index for each UTF-8 cluster end byte offset.
var u16Ends=new Int32Array(clusterCount);
var prevByte=0,u16Pos=0;
for(var i=0;i<clusterCount;++i){
var endByte=HEAPU32[eb+i]|0;
if(endByte<prevByte||endByte>lineLen)return 0;
var seg=endByte>prevByte?st.dec(linePtr+prevByte,endByte-prevByte):"";
u16Pos+=seg.length;u16Ends[i]=u16Pos;prevByte=endByte;}
// Prefer browser TextMetrics.getSelectionRects when actually exposed by the host.
if(fullMetrics&&typeof fullMetrics.getSelectionRects==="function"){
var usedNative=true,prevU16=0,lastX=rtl?totalW:0;
function isZwCtrl(s){if(!s.length)return true;for(var i=0;i<s.length;++i){var u=s.charCodeAt(i);
if(u!==0x061c&&u!==0x2060&&u!==0xfeff&&!(u>=0x200b&&u<=0x200f)&&!(u>=0x202a&&u<=0x202e)&&!(u>=0x2066&&u<=0x2069))return false;}return true;}
for(var k=0;k<clusterCount;++k){
var curU16=u16Ends[k];
var segText=curU16>prevU16?fullStr.slice(prevU16,curU16):"";
if(isZwCtrl(segText)){HEAPF32[lb+k]=lastX;HEAPF32[tb+k]=lastX;prevU16=curU16;continue;}
var rects=curU16>prevU16?fullMetrics.getSelectionRects(prevU16,curU16):null;
if(!rects||rects.length===0){usedNative=false;break;}
var minX=rects[0].x,maxX=rects[0].x+rects[0].width;
for(var r=1;r<rects.length;++r){
var rx0=rects[r].x,rx1=rects[r].x+rects[r].width;
if(rx0<minX)minX=rx0;if(rx1>maxX)maxX=rx1;}
if(rtl){HEAPF32[lb+k]=maxX;HEAPF32[tb+k]=minX;lastX=minX;}
else{HEAPF32[lb+k]=minX;HEAPF32[tb+k]=maxX;lastX=maxX;}
prevU16=curU16;}
if(usedNative)return 2;}
// Clean fallback when TextMetrics cluster/selection APIs are absent: measure cumulative
// UTF-8 grapheme prefixes without ever claiming certified shaping.
var prevW=0;
for(var j=0;j<clusterCount;++j){
var endB=HEAPU32[eb+j]|0;
var prefixW=endB>=lineLen?totalW:(endB>0?cx.measureText(st.dec(linePtr,endB)).width:0);
if(!Number.isFinite(prefixW)||prefixW<prevW)prefixW=prevW;
if(rtl){
HEAPF32[lb+j]=Math.max(0,totalW-prevW);
HEAPF32[tb+j]=Math.max(0,totalW-prefixW);
}else{
HEAPF32[lb+j]=prevW;
HEAPF32[tb+j]=prefixW;}
prevW=prefixW;}
return 1;}catch(e){return 0;}
});

#endif // defined(__EMSCRIPTEN__)

namespace detail {

void QueryWebCanvasTextMetricsCaps(bool& outHostAvailable, bool& outGetIndexFromOffset, bool& outGetTextClusters,
                                   bool& outGetSelectionRects) noexcept {
    outHostAvailable = false;
    outGetIndexFromOffset = false;
    outGetTextClusters = false;
    outGetSelectionRects = false;
#if defined(__EMSCRIPTEN__)
    if (!IsWebCanvasGlyphAvailable()) {
        return;
    }
    const int mask = NovaWebCanvasProbeTextMetricsCapsJs();
    outHostAvailable = (mask & 1) != 0;
    outGetIndexFromOffset = (mask & 2) != 0;
    outGetTextClusters = (mask & 4) != 0;
    outGetSelectionRects = (mask & 8) != 0;
#endif
}

bool MeasureWebCanvasLineClusters(StringView family, uint16_t pixelSize, uint16_t weight, uint8_t style, float scale,
                                  bool rtl, StringView lineUtf8, Span<const uint32_t> clusterByteEnds,
                                  Span<float> outClusterLeadingX, Span<float> outClusterTrailingX,
                                  bool& outUsedTextMetricsClusterApi) noexcept {
    outUsedTextMetricsClusterApi = false;
    if (lineUtf8.IsEmpty() || lineUtf8.Data() == nullptr || lineUtf8.Size() > 4096u || clusterByteEnds.IsEmpty() ||
        outClusterLeadingX.Size() != clusterByteEnds.Size() || outClusterTrailingX.Size() != clusterByteEnds.Size()) {
        return false;
    }
    if (!ValidateUtf8(lineUtf8.Data(), lineUtf8.Size()).IsValid()) {
        return false;
    }
    uint32_t prev = 0u;
    for (size_t i = 0u; i < clusterByteEnds.Size(); ++i) {
        const uint32_t end = clusterByteEnds[i];
        if (end < prev || end > lineUtf8.Size()) {
            return false;
        }
        prev = end;
    }
#if defined(__EMSCRIPTEN__)
    if (!IsWebCanvasGlyphAvailable()) {
        return false;
    }
    const uint16_t clampedPx = ClampWebPixelSize(pixelSize);
    const float effectiveScale = ClampWebScale(scale);
    const int32_t scaledPx = RoundToInt32Web(static_cast<float>(clampedPx) * effectiveScale);
    if (scaledPx < 1 || scaledPx > 512 || family.Size() > static_cast<size_t>(INT32_MAX) ||
        clusterByteEnds.Size() > static_cast<size_t>(INT32_MAX)) {
        return false;
    }
    const int rc = NovaWebCanvasMeasureLineClustersJs(
        family.Data(), static_cast<int>(family.Size()), scaledPx, static_cast<int>(weight), static_cast<int>(style),
        rtl ? 1 : 0, lineUtf8.Data(), static_cast<int>(lineUtf8.Size()), clusterByteEnds.Data(),
        static_cast<int>(clusterByteEnds.Size()), outClusterLeadingX.Data(), outClusterTrailingX.Data());
    if (rc <= 0) {
        return false;
    }
    outUsedTextMetricsClusterApi = (rc == 2);
    return true;
#else
    (void)family;
    (void)pixelSize;
    (void)weight;
    (void)style;
    (void)scale;
    (void)rtl;
    return false;
#endif
}

} // namespace detail

uint64_t WebCanvasGlyphRasterizer::MetricsJsCallCount() const noexcept { return m_metricsJsCalls; }

} // namespace nova::ui
