#include <windows.h>
#undef interface
#include <gdi.h>
#include <math.h>
#include <png.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "handle.h"
#include "cursormgr.h"
#include "sdc.h"
#include "metafile.h"
#include "SConnection.h"
#include "tostring.h"
#include "uniconv.h"
#include "log.h"
#define kLogTag "gdi"
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <fontconfig/fontconfig.h>


#ifndef kCTStrikethroughStyleAttributeName
#define kCTStrikethroughStyleAttributeName CFSTR("NSStrikethroughStyle")
#endif
#ifndef kCTStrikethroughColorAttributeName
#define kCTStrikethroughColorAttributeName CFSTR("NSStrikethroughColor")
#endif

static inline bool CGAffineTransformIsInvertible_shim(CGAffineTransform t) {
    if (!isfinite(t.a) || !isfinite(t.b) || !isfinite(t.c) || !isfinite(t.d) || !isfinite(t.tx) || !isfinite(t.ty))
        return false;
    double det = t.a * t.d - t.b * t.c;
    return det != 0.0;
}
#define CGAffineTransformIsInvertible(t) CGAffineTransformIsInvertible_shim(t)

#ifndef _GRADIENT_TRIANGLE_DEFINED
#define _GRADIENT_TRIANGLE_DEFINED
typedef struct _GRADIENT_TRIANGLE {
    ULONG Vertex1;
    ULONG Vertex2;
    ULONG Vertex3;
} GRADIENT_TRIANGLE, *PGRADIENT_TRIANGLE;
#endif

#ifndef _MACHO_UNICHAR
#define _MACHO_UNICHAR
typedef unsigned short unichar;
#endif

#define kLogTag "gdi"

// --- GdiBitmap: CGImageRef-backed bitmap, analogous to cairo_surface_t ---
//   image  : CGImageRef 是 lazy 创建的主体对象（类似 cairo_surface_t），引用 data 缓冲区。
//            CGImageRef 是不可变的，CoreGraphics 可能在首次绘制后内部缓存像素。
//            当 data 被修改（CGBitmapContext 绘制或外部直接写）后，必须调用 markDirty()
//            释放旧 CGImageRef，下次 getImage() 会重新创建以反映最新像素。
//   data   : 后端像素缓冲区，与 CGImageRef 共享同一块内存（NULL release callback）。
enum GdiBmpFormat {
    GDI_BMP_INVALID = -1,
    GDI_BMP_ARGB32  = 0,
    GDI_BMP_RGB24   = 1,
    GDI_BMP_A1      = 2,
};

struct GdiBitmap {
    CGImageRef image;   // lazy 创建，markDirty() 后释放，下次 getImage() 重建
    unsigned char *data;
    int width;
    int height;
    int stride;
    int format; // GdiBmpFormat
    bool ownsData;

    GdiBitmap() : image(nullptr), data(nullptr), width(0), height(0), stride(0), format(GDI_BMP_INVALID), ownsData(false) {}
    ~GdiBitmap(){
        if (image)
            CGImageRelease(image);
        if (ownsData && data)
            free(data);
    }
    // Lazy 创建 CGImageRef。返回 retained 引用（调用者负责 CGImageRelease）。
    CGImageRef getImage();

    // 标记 data 已修改，释放缓存的 CGImageRef，下次 getImage() 将重建。
    void markDirty()
    {
        if (image)
        {
            CGImageRelease(image);
            image = nullptr;
        }
    }
};

// 从 data 缓冲区创建 CGImageRef（NULL release callback，不持有 data）
static CGImageRef CreateCGImageFromData(unsigned char *data, int width, int height, int stride, int format)
{
    if (format != GDI_BMP_ARGB32 && format != GDI_BMP_RGB24)
        return nullptr;
    if (!data || width <= 0 || height <= 0)
        return nullptr;

    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, data, (size_t)stride * (size_t)height, NULL);
    if (!provider)
        return nullptr;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo bitmapInfo;
    if (format == GDI_BMP_ARGB32)
        bitmapInfo = kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little;
    else
        bitmapInfo = kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little;
    CGImageRef image = CGImageCreate(width, height, 8, 32, stride, cs, bitmapInfo, provider, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(provider);
    return image;
}


static GdiBitmap *GdiBitmapCreateForData(unsigned char *data, int width, int height, int stride, int format)
{
    GdiBitmap *bmp = new GdiBitmap();
    bmp->width = width;
    bmp->height = height;
    bmp->stride = stride;
    bmp->format = format;
    bmp->data = data;
    bmp->ownsData = false;
    return bmp;
}

static GdiBitmap *GdiBitmapCreate(int width, int height, int format)
{
    GdiBitmap *bmp = new GdiBitmap();
    bmp->width = width;
    bmp->height = height;
    bmp->format = format;
    if (format == GDI_BMP_A1)
        bmp->stride = (width + 7) / 8;
    else
        bmp->stride = width * 4;
    bmp->data = (unsigned char *)calloc((size_t)bmp->stride * (size_t)height, 1);
    bmp->ownsData = true;
    return bmp;
}


CGImageRef GdiBitmap::getImage()
    {
        if (!image)
            image = CreateCGImageFromData(data, width, height, stride, format);
        if (image)
            CGImageRetain(image);
        return image;
    }
// --- end GdiBitmap ---

EXTERN_C BOOL Swinx_DumpBmp(HBITMAP bmp, const char *path)
{
    return FALSE;
}

struct CairoColor
{
    double r, g, b, a;
    CairoColor(COLORREF crSrc)
    {
        r = GetRValue(crSrc) / 255.0;
        g = GetGValue(crSrc) / 255.0;
        b = GetBValue(crSrc) / 255.0;
        a = GetAValue(crSrc) / 255.0;
    }
};

struct LOGPENEX : LOGPEN
{
    std::vector<double> dash;
    HBRUSH patternBrush;
    LOGPENEX()
        : patternBrush(nullptr)
    {
    }
    ~LOGPENEX()
    {
        if (patternBrush)
            DeleteObject(patternBrush);
    }
};

static void gdi_bmp_free(void *ptr)
{
    delete (GdiBitmap *)ptr;
}

static void gdi_pen_free(void *ptr)
{
    LOGPEN *lpen = (LOGPEN *)ptr;
    if((lpen->lopnStyle & PS_STYLE_MASK) == PS_USERSTYLE)
    {
        LOGPENEX *lpex = (LOGPENEX *)ptr;
        delete lpex;
    }
    else
    {
        delete lpen;
    }
}

static CGImageRef CreateCGImageFromBitmap(HBITMAP hbmp)
{
    if (!hbmp)
        return NULL;
    GdiBitmap *surf = (GdiBitmap *)GetGdiObjPtr(hbmp);
    if (!surf)
        return NULL;
    return surf->getImage();
}

struct GradientDetail
{
    std::vector<GRADIENTITEM> items;
    GRADIENTINFO info;
};
// CGGradient 绘制所需的几何信息（替代 CGShadingRef，避免 CGFunctionRef 回调）
struct GradientDrawInfo
{
    CGGradientRef gradient;  // retained, released in dtor
    bool isRadial;
    CGPoint p0, p1;          // axial: start,end; radial: center0,center1
    CGFloat r0, r1;          // radial only
};

extern float getScale();
struct PatternInfo
{
    TILEMODE tileMode;
    BOOL useBmp;
    double alpha;
    union {
        HBITMAP bmp;
        GradientDetail *gradientDetail;
    } data;

    // Cached CG pattern (CGPatternRef for bitmap; GradientDrawInfo* for gradient) — kept in a void* to avoid header pollution
    void *cgPattern;   // retained CF type or heap struct, released in ~PatternInfo()
    int   cgPatternType; // 0=none, 1=CGPatternRef (bitmap tile), 2=GradientDrawInfo* (gradient)
    double cached_wid, cached_hei, cached_x, cached_y;

    PatternInfo()
        : cgPattern(nullptr)
        , cgPatternType(0)
        , cached_wid(0)
        , cached_hei(0)
        , cached_x(0)
        , cached_y(0)
    {
    }

    ~PatternInfo()
    {
        releaseCachedPattern();
        if (useBmp)
        {
            assert(data.bmp);
            DeleteObject(data.bmp);
        }
        else
        {
            delete data.gradientDetail;
        }
    }

    void releaseCachedPattern()
    {
        if (cgPattern)
        {
            if (cgPatternType == 2)
            {
                GradientDrawInfo *gdi = (GradientDrawInfo *)cgPattern;
                if (gdi->gradient) CGGradientRelease(gdi->gradient);
                delete gdi;
            }
            else
            {
                CFRelease(cgPattern);
            }
            cgPattern = nullptr;
        }
        cgPatternType = 0;
    }

    struct fPoint
    {
        double fX;
        double fY;
        void set(double x_, double y_)
        {
            fX = x_;
            fY = y_;
        }
        void offset(double dx, double dy)
        {
            fX += dx;
            fY += dy;
        }
    };

    static bool fequal(float a, float b)
    {
        return fabs(a - b) < 1e-10;
    }
    static void calc_linear_endpoint(float angle, double wid, double hei, fPoint skPts[2])
    {
        double halfWid = wid / 2;
        double halfHei = hei / 2;

        // 1. 归一化角度到 [0, 360)
        float a = fmodf(angle, 360.0f);
        if (a < 0) a += 360.0f;

        // 2. 处理轴对齐的特殊情况（0°, 90°, 180°, 270°）
        if (fequal(a, 90.0f) || fequal(a, 270.0f))
        {
            skPts[0].set((float)halfWid, 0.0f);
            skPts[1].set((float)halfWid, (float)hei);
            return;
        }
        if (fequal(a, 0.0f) || fequal(a, 180.0f))
        {
            skPts[0].set(0.0f, (float)halfHei);
            skPts[1].set((float)wid, (float)halfHei);
            return;
        }

        // 3. 确定象限，并计算参考角度（第一象限 0~90°）
        int quadrant = (int)(a / 90.0f);
        float ref_angle = a - quadrant * 90.0f;   // 0~90°
        float rad = ref_angle * M_PI / 180.0f;
        float tan_angle = tan(rad);
        float cot_angle = 1.0f / tan_angle;      // 避免除零（ref_angle不会是0或90）

        // 4. 计算第一象限下的两个交点（相对于矩形中心，中心为(0,0)）
        fPoint p1, p2;
        // 与左右边（x = -halfWid 和 x = halfWid）的交点 y 坐标
        float y_left  = -halfWid * tan_angle;
        float y_right =  halfWid * tan_angle;

        // 与上下边（y = -halfHei 和 y = halfHei）的交点 x 坐标
        float x_top    = -halfHei * cot_angle;
        float x_bottom =  halfHei * cot_angle;

        // 根据 y_right 是否在 [-halfHei, halfHei] 内选择使用哪一组交点
        if (fabs(y_right) <= halfHei + 1e-9f)
        {
            // 直线与左右边相交
            p1.set((float)-halfWid, (float)y_left);
            p2.set((float) halfWid, (float)y_right);
        }
        else
        {
            // 直线与上下边相交
            p1.set((float)x_top,    (float)-halfHei);
            p2.set((float)x_bottom, (float) halfHei);
        }

        // 5. 根据实际象限对交点坐标进行镜像变换
        fPoint transformed[2];
        switch (quadrant)
        {
        case 0: // 0° ~ 90°
            transformed[0] = p1;
            transformed[1] = p2;
            break;
        case 1: // 90° ~ 180°
            transformed[0].set(-p1.fX,  p1.fY);
            transformed[1].set(-p2.fX,  p2.fY);
            break;
        case 2: // 180° ~ 270°
            transformed[0].set(-p1.fX, -p1.fY);
            transformed[1].set(-p2.fX, -p2.fY);
            break;
        case 3: // 270° ~ 360°
        default:
            transformed[0].set( p1.fX, -p1.fY);
            transformed[1].set( p2.fX, -p2.fY);
            break;
        }

        // 6. 将交点平移到实际矩形坐标系（左上角为原点）
        skPts[0].set((float)(transformed[0].fX + halfWid),
            (float)(transformed[0].fY + halfHei));
        skPts[1].set((float)(transformed[1].fX + halfWid),
            (float)(transformed[1].fY + halfHei));
    }

    CGPatternRef createBitmapPattern(CGImageRef tileImg, double x, double y)
    {
        if (!tileImg) return nullptr;
        size_t tileW = CGImageGetWidth(tileImg);
        size_t tileH = CGImageGetHeight(tileImg);
        if (tileW == 0 || tileH == 0) return nullptr;
        CGRect patternBounds = CGRectMake(0, 0, (CGFloat)tileW, (CGFloat)tileH);
        // pattern matrix: tile is drawn in pattern space; we translate by (x,y) so
        // tile origin aligns with user-space (x,y), matching cairo's cairo_pattern_set_matrix(translate).
        float scale = 1.0f/getScale();
        CGAffineTransform mtxScale = CGAffineTransformMakeScale(scale,scale);
        CGAffineTransform mtxTrans = CGAffineTransformMakeTranslation(-x, y);
        CGAffineTransform mtxPattern = CGAffineTransformConcat(mtxTrans,mtxScale);
        CGPatternCallbacks callbacks = {
            0,
            // drawPattern callback: tile the image
            [](void *info, CGContextRef ctx) {
                CGImageRef img = (CGImageRef)info;
                if (!img) return;
                size_t w = CGImageGetWidth(img);
                size_t h = CGImageGetHeight(img);
                CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), img);
            },
            // releaseInfo callback: release the image when pattern is released
            [](void *info) {
                if (info) CGImageRelease((CGImageRef)info);
            }
        };
        // Retain a reference for the pattern callbacks (info = CGImageRef retained here)
        CGImageRef infoImg = CGImageCreateCopy(tileImg);
        return CGPatternCreate(infoImg, patternBounds, mtxPattern,
                              (CGFloat)tileW, (CGFloat)tileH,
                              kCGPatternTilingConstantSpacing, true, // colored pattern
                              &callbacks);
    }

    // Build / return the cached pattern for the given drawing rect & offset.
    // Returns true if a CG pattern (bitmap tile or gradient shading) was built and
    // should be applied via CGContextSetFillPattern / CGContextSetShading.
    // If this returns true, outPattern / outType are set (borrowed, don't release).
    bool getOrCreate(CGContextRef ctx, double wid, double hei, double x, double y,
                     void *&outPattern, int &outType)
    {
        (void)ctx; // unused (may be useful later for context-resident caches)
        if (cgPattern && cached_wid == wid && cached_hei == hei && cached_x == x && cached_y == y)
        {
            outPattern = cgPattern;
            outType   = cgPatternType;
            return true;
        }
        releaseCachedPattern();
        cached_wid = wid; cached_hei = hei; cached_x = x; cached_y = y;

        if (useBmp)
        {
            GdiBitmap *surf = (GdiBitmap *)GetGdiObjPtr(data.bmp);
            if (!surf) return false;
            CGImageRef tileImg = CreateCGImageFromBitmap(data.bmp);
            if (!tileImg) return false;
            CGPatternRef pat = createBitmapPattern(tileImg, x, y);
            CGImageRelease(tileImg);
            if (!pat) return false;
            cgPattern     = (void *)pat;
            cgPatternType = 1;
            outPattern    = cgPattern;
            outType       = 1;
            return true;
        }
        else
        {
            if (!data.gradientDetail || data.gradientDetail->items.empty()) return false;
            const GradientDetail &gd = *data.gradientDetail;
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            CGFunctionRef func = nullptr;
            if (gd.info.type == grad_linear)
            {
                fPoint endPts[2];
                calc_linear_endpoint(gd.info.angle, wid, hei, endPts);
                endPts[0].fX += x; endPts[0].fY += y;
                endPts[1].fX += x; endPts[1].fY += y;
                // Build gradient function from color stops
                size_t n = gd.items.size();
                std::vector<CGFloat> locations(n);
                std::vector<CGFloat> colors(n * 4);
                for (size_t i = 0; i < n; i++)
                {
                    CairoColor cr(gd.items[i].cr);
                    CGFloat a = (CGFloat)(cr.a * alpha);
                    locations[i]     = (CGFloat)gd.items[i].pos;
                    colors[i * 4 + 0] = (CGFloat)cr.r;
                    colors[i * 4 + 1] = (CGFloat)cr.g;
                    colors[i * 4 + 2] = (CGFloat)cr.b;
                    colors[i * 4 + 3] = a;
                }
                CGGradientRef gradient = CGGradientCreateWithColorComponents(cs, &colors[0], &locations[0], n);
                CGColorSpaceRelease(cs);
                if (!gradient) return false;
                GradientDrawInfo *gdi = new GradientDrawInfo;
                gdi->gradient = gradient;
                gdi->isRadial = false;
                gdi->p0 = CGPointMake(endPts[0].fX, endPts[0].fY);
                gdi->p1 = CGPointMake(endPts[1].fX, endPts[1].fY);
                gdi->r0 = gdi->r1 = 0;
                cgPattern     = (void *)gdi;
                cgPatternType = 2;
                outPattern    = cgPattern;
                outType       = 2;
                return true;
            }
            else if (gd.info.type == grad_radial)
            {
                float cx0 = (float)(wid * gd.info.radial.centerX + x);
                float cy0 = (float)(hei * gd.info.radial.centerY + y);
                float r   = (float)gd.info.radial.radius;
                size_t n = gd.items.size();
                std::vector<CGFloat> locations(n);
                std::vector<CGFloat> colors(n * 4);
                for (size_t i = 0; i < n; i++)
                {
                    CairoColor cr(gd.items[i].cr);
                    CGFloat a = (CGFloat)(cr.a * alpha);
                    locations[i]     = (CGFloat)gd.items[i].pos;
                    colors[i * 4 + 0] = (CGFloat)cr.r;
                    colors[i * 4 + 1] = (CGFloat)cr.g;
                    colors[i * 4 + 2] = (CGFloat)cr.b;
                    colors[i * 4 + 3] = a;
                }
                CGGradientRef gradient = CGGradientCreateWithColorComponents(cs, &colors[0], &locations[0], n);
                CGColorSpaceRelease(cs);
                if (!gradient) return false;
                GradientDrawInfo *gdi = new GradientDrawInfo;
                gdi->gradient = gradient;
                gdi->isRadial = true;
                gdi->p0 = CGPointMake(cx0, cy0);
                gdi->p1 = CGPointMake(cx0, cy0);
                gdi->r0 = 0;
                gdi->r1 = (CGFloat)r;
                cgPattern     = (void *)gdi;
                cgPatternType = 2;
                outPattern    = cgPattern;
                outType       = 2;
                return true;
            }
            else if (gd.info.type == grad_sweep)
            {
                // CoreGraphics 没有与 SOUI sweep（锥形）渐变一一对应的填充路径，
                // 这里退回首位色标纯色，至少保住主色调；由 ApplyBrush 负责取色。
                // cairo 后端已经用 mesh pattern 实现了真正的 sweep，补齐 apple 前
                // 这条路径只告警一次，不做无声降级。
                CGColorSpaceRelease(cs);
                static bool s_warnedSweep = false;
                if (!s_warnedSweep)
                {
                    s_warnedSweep = true;
                    SLOG_STMW() << "grad_sweep not implemented on apple backend, falling back to first-stop solid color";
                }
                return false;
            }
            CGColorSpaceRelease(cs);
            return false;
        }
    }
};

static void gdi_brush_free(void *ptr)
{
    LOGBRUSH *plogbr = (LOGBRUSH *)ptr;
    if (plogbr->lbStyle == BS_PATTERN)
    {
        PatternInfo *info = (PatternInfo *)plogbr->lbHatch;
        delete info;
    }
    delete plogbr;
}

static void gdi_font_free(void *ptr)
{
    delete (LOGFONTA *)ptr;
}

HGDIOBJ InitGdiObj(int type, void *ptr)
{
    FreeHandlePtr cbFree = nullptr;
    switch (type)
    {
    case OBJ_BITMAP:
        cbFree = gdi_bmp_free;
        break;
    case OBJ_PEN:
        cbFree = gdi_pen_free;
        break;
    case OBJ_BRUSH:
        cbFree = gdi_brush_free;
        break;
    case OBJ_FONT:
        cbFree = gdi_font_free;
        break;
    }
    return new _Handle(type, ptr, cbFree);
}

int GetObjectType(HGDIOBJ hgdiobj)
{
    return ToGdiHandle(hgdiobj)->type;
}

void *GetGdiObjPtr(HGDIOBJ hgdiobj)
{
    return ToGdiHandle(hgdiobj)->ptr;
}

void SetGdiObjPtr(HGDIOBJ hgdiObj, void *ptr)
{
    ToGdiHandle(hgdiObj)->ptr = ptr;
}

HGDIOBJ RefGdiObj(HGDIOBJ hgdiObj)
{
    return AddHandleRef(ToGdiHandle(hgdiObj));
}

static bool IsNullPen(HPEN hpen)
{
    LOGPEN *pen = (LOGPEN *)GetGdiObjPtr(hpen);
    return pen->lopnStyle == PS_NULL;
}

// Brush kind returned to callers.  Some drawing APIs need to branch on the brush type:
// - kBrushColor:   fill uses CGContextFillPath/FillRect after SetRGBFillColor
// - kBrushPattern: fill uses CGContextFillPath/FillRect after SetFillPattern (colored pattern)
// - kBrushShading: fill uses CGContextDrawLinearGradient/CGContextDrawRadialGradient instead of FillPath/FillRect
enum BrushKind { kBrushColor = 0, kBrushPattern = 1, kBrushShading = 2 };

static bool ApplyBrush(HDC hdc, HBRUSH hbr, double wid, double hei, double x, double y,
                       BrushKind *outKind = nullptr, void **outPatternObj = nullptr);


static bool ApplyPen(HDC hdc, HPEN hpen, double wid, double hei, double x, double y)
{
    CGContextRef ctx = hdc->cgCtx;
    LOGPEN *pen = (LOGPEN *)GetGdiObjPtr(hpen);
    if (pen->lopnStyle == PS_NULL)
        return false;

    // Cosmetic pens always have width 1; geometric pens use the specified width
    double width = pen->lopnWidth.x;
    CGContextSetLineWidth(ctx, width);

    // For pens created via ExtCreatePen (identified by PS_USERSTYLE), apply the brush if one is attached
    if ((pen->lopnStyle & PS_STYLE_MASK) == PS_USERSTYLE)
    {
        LOGPENEX *lpex = (LOGPENEX *)pen;
        if (lpex->patternBrush)
        {
            double patternWidth = (wid > 0) ? wid : 1.0;
            double patternHeight = (hei > 0) ? hei : 1.0;
            if (!ApplyBrush(hdc, lpex->patternBrush, patternWidth, patternHeight, x, y))
            {
                CairoColor cr(pen->lopnColor);
                CGContextSetRGBStrokeColor(ctx, cr.r, cr.g, cr.b, cr.a);
            }
        }
        else
        {
            CairoColor cr(pen->lopnColor);
            CGContextSetRGBStrokeColor(ctx, cr.r, cr.g, cr.b, cr.a);
        }
    }
    else
    {
        CairoColor cr(pen->lopnColor);
        CGContextSetRGBStrokeColor(ctx, cr.r, cr.g, cr.b, cr.a);
    }
    
    // Handle dash patterns for line style
    switch (pen->lopnStyle & PS_STYLE_MASK)
    {
    case PS_DASH:
    {
        static CGFloat dashes_dash[] = { 5.0, 5.0 };
        CGContextSetLineDash(ctx, 0.0, dashes_dash, ARRAYSIZE(dashes_dash));
    }
    break;
    case PS_DOT:
    {
        static CGFloat dashes_dot[] = { 1.0, 3.0 };
        CGContextSetLineDash(ctx, 0.0, dashes_dot, ARRAYSIZE(dashes_dot));
    }
    break;
    case PS_DASHDOT:
    {
        static CGFloat dashes_dashdot[] = { 5.0, 5.0, 1.0, 5.0 };
        CGContextSetLineDash(ctx, 0.0, dashes_dashdot, ARRAYSIZE(dashes_dashdot));
    }
    break;
    case PS_DASHDOTDOT:
    {
        static CGFloat dashes_dashdotdot[] = { 5.0, 5.0, 1.0, 5.0, 1.0, 5.0 };
        CGContextSetLineDash(ctx, 0.0, dashes_dashdotdot, ARRAYSIZE(dashes_dashdotdot));
    }
    break;
    case PS_SOLID:
    {
        CGContextSetLineDash(ctx, 0.0, nullptr, 0);
    }
    break;
    case PS_USERSTYLE:
    {
        LOGPENEX *lp = (LOGPENEX *)pen;
        CGContextSetLineDash(ctx, 0.0, (const CGFloat*)lp->dash.data(), lp->dash.size());
    }
    break;
    }
    CGContextSetLineCap(ctx, kCGLineCapSquare);
    switch (pen->lopnStyle & PS_ENDCAP_MASK)
    {
    case PS_ENDCAP_ROUND:
        CGContextSetLineCap(ctx, kCGLineCapRound);
        break;
    case PS_ENDCAP_SQUARE:
        CGContextSetLineCap(ctx, kCGLineCapSquare);
        break;
    case PS_ENDCAP_FLAT:
        CGContextSetLineCap(ctx, kCGLineCapButt);
        break;
    }
    CGContextSetLineJoin(ctx, kCGLineJoinMiter);
    switch (pen->lopnStyle & PS_JOIN_MASK)
    {
    case PS_JOIN_ROUND:
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        break;
    case PS_JOIN_BEVEL:
        CGContextSetLineJoin(ctx, kCGLineJoinBevel);
        break;
    case PS_JOIN_MITER:
        CGContextSetLineJoin(ctx, kCGLineJoinMiter);
        break;
    }
    return true;
}

// must call after ApplyPen, ApplyBrush
// Maps Windows ROP2 codes to CoreGraphics blend modes, mirroring cairo/gdi.cpp.
// Cairo operator          -> CG blend mode
//   CAIRO_OPERATOR_DIFFERENCE -> kCGBlendModeDifference
//   CAIRO_OPERATOR_XOR        -> kCGBlendModeXOR
//   CAIRO_OPERATOR_OVER       -> kCGBlendModeNormal
//   CAIRO_OPERATOR_SOURCE     -> kCGBlendModeCopy
//   CAIRO_OPERATOR_ADD        -> kCGBlendModePlusLighter
//   CAIRO_OPERATOR_CLEAR      -> kCGBlendModeClear
//   CAIRO_OPERATOR_SATURATE   -> (no CG equivalent, fall back to Normal)
static void ApplyRop2(CGContextRef cr, int rop2)
{
    switch (rop2)
    {
    case R2_BLACK:
        // Result is always black: source=black + Over.
        CGContextSetRGBStrokeColor(cr, 0.0, 0.0, 0.0, 1.0);
        CGContextSetRGBFillColor(cr, 0.0, 0.0, 0.0, 1.0);
        CGContextSetBlendMode(cr, kCGBlendModeNormal);
        break;
    case R2_WHITE:
        // Result is always white: source=white + Over.
        CGContextSetRGBStrokeColor(cr, 1.0, 1.0, 1.0, 1.0);
        CGContextSetRGBFillColor(cr, 1.0, 1.0, 1.0, 1.0);
        CGContextSetBlendMode(cr, kCGBlendModeNormal);
        break;
    case R2_NOT:
    case DSTINVERT:
        // Invert destination: source=white + Difference => |1 - Dst|.
        CGContextSetRGBStrokeColor(cr, 1.0, 1.0, 1.0, 1.0);
        CGContextSetRGBFillColor(cr, 1.0, 1.0, 1.0, 1.0);
        CGContextSetBlendMode(cr, kCGBlendModeDifference);
        break;
    case R2_NOP:
        // No change: transparent source + Over draws nothing.
        CGContextSetAlpha(cr, 0.0);
        CGContextSetBlendMode(cr, kCGBlendModeNormal);
        break;
    case R2_COPYPEN:
    case SRCCOPY:
        // Copy source to destination.
        CGContextSetBlendMode(cr, kCGBlendModeCopy);
        break;
    case R2_EXT_OVER:
        CGContextSetBlendMode(cr, kCGBlendModeNormal);
        break;
    case R2_EXT_IN:
        CGContextSetBlendMode(cr, kCGBlendModeSourceIn);
        break;
    case R2_EXT_OUT:
        CGContextSetBlendMode(cr, kCGBlendModeSourceOut);
        break;
    case R2_EXT_ATOP:
        CGContextSetBlendMode(cr, kCGBlendModeSourceAtop);
        break;
    case R2_EXT_DEST:
    case R2_EXT_DEST_OVER:
        CGContextSetBlendMode(cr, kCGBlendModeDestinationOver);
        break;
    case R2_EXT_DEST_IN:
        CGContextSetBlendMode(cr, kCGBlendModeDestinationIn);
        break;
    case R2_EXT_DEST_OUT:
        CGContextSetBlendMode(cr, kCGBlendModeDestinationOut);
        break;
    case R2_EXT_DEST_ATOP:
        CGContextSetBlendMode(cr, kCGBlendModeDestinationAtop);
        break;
    case R2_EXT_XOR:
        CGContextSetBlendMode(cr, kCGBlendModeXOR);
        break;
    case SRCAND:
    case R2_EXT_ADD:
        CGContextSetBlendMode(cr, kCGBlendModePlusLighter);
        break;
    case R2_EXT_SATURATE:
        // CG has no direct saturate blend; fall back to Normal.
        CGContextSetBlendMode(cr, kCGBlendModeNormal);
        break;
    case SRCINVERT:
        // Cairo maps this to CAIRO_OPERATOR_DIFFERENCE (result = |Src - Dst|).
        CGContextSetBlendMode(cr, kCGBlendModeDifference);
        break;
    case R2_EXT_CLEAR:
        CGContextSetBlendMode(cr, kCGBlendModeClear);
        break;
    default:
        printf("not supported rop2: %d\n", rop2);
        break;
    }
}

static bool IsNullBrush(HBRUSH hbr)
{
    if (IS_INTRESOURCE(hbr))
        return false;
    LOGBRUSH *br = (LOGBRUSH *)GetGdiObjPtr(hbr);
    return br->lbStyle == BS_NULL;
}

static bool IsPatternBrush(HBRUSH hbr)
{
    if (IS_INTRESOURCE(hbr))
        return false;
    LOGBRUSH *br = (LOGBRUSH *)GetGdiObjPtr(hbr);
    return br->lbStyle == BS_PATTERN;
}

static bool ApplyBrush(HDC hdc, HBRUSH hbr, double wid, double hei, double x, double y,
                       BrushKind *outKind, void **outPatternObj)
{
    CGContextRef ctx = hdc->cgCtx;
    BrushKind kind = kBrushColor;
    void *patternObj = nullptr;
    if (hbr == 0)
        return false;
    if (IS_INTRESOURCE(hbr))
    {
        hbr = GetSysColorBrush((int)(UINT_PTR)hbr - 1);
        if (!hbr)
            return false;
    }
    if (ToGdiHandle(hbr)->type != OBJ_BRUSH)
        return false;
    LOGBRUSH *br = (LOGBRUSH *)GetGdiObjPtr(hbr);
    if (br->lbStyle == BS_NULL)
        return false;
    // Helper: set both fill and stroke color so ApplyBrush works for both fill and pen contexts.
    // (For pen-using pattern brushes we still normally fall through to color.)
    auto setColor = [&](double r, double g, double b, double a) {
        CGContextSetRGBFillColor(ctx, r, g, b, a);
        CGContextSetRGBStrokeColor(ctx, r, g, b, a);
    };
    bool ret = true;
    switch (br->lbStyle)
    {
    case BS_SOLID:
    {
        CairoColor cr(br->lbColor);
        setColor(cr.r, cr.g, cr.b, cr.a);
    }
    break;
    case BS_PATTERN:
    {
        PatternInfo *info = (PatternInfo *)br->lbHatch;
        if (!info) {
            setColor(1.0, 1.0, 1.0, 1.0);
            break;
        }
        // bitmap pattern: 使用 brushOrg 作为 pattern 平铺起点（对齐 cairo）
        if (info->useBmp) {
            x = -hdc->brushOrg.x;
            y = -hdc->brushOrg.y;
        }
        void *pat = nullptr;
        int patType = 0;
        if (info->getOrCreate(ctx, wid, hei, x, y, pat, patType))
        {
            if (patType == 1)
            {
                // Colored CGPattern: fill with CGContextSetFillPattern + pattern colorSpace
                CGPatternRef pattern = (CGPatternRef)pat;
                CGColorSpaceRef cs = CGColorSpaceCreatePattern(NULL);
                CGContextSetFillColorSpace(ctx, cs);
                CGContextSetStrokeColorSpace(ctx, cs);
                CGFloat alpha = (CGFloat)info->alpha;
                CGContextSetFillPattern(ctx, pattern, &alpha);
                CGContextSetStrokePattern(ctx, pattern, &alpha);
                CGColorSpaceRelease(cs);
                kind = kBrushPattern;
                patternObj = pat;
            }
            else if (patType == 2)
            {
                // GradientDrawInfo: callers should use CGContextDrawLinearGradient/RadialGradient (no fill/stroke call).
                // We still set a solid fallback color just in case the caller falls back.
                CairoColor cr(info->data.gradientDetail->items[0].cr);
                cr.a *= info->alpha;
                setColor(cr.r, cr.g, cr.b, cr.a);
                kind = kBrushShading;
                patternObj = pat;
            }
            else
            {
                setColor(1.0, 1.0, 1.0, 1.0);
            }
        }
        else
        {
            // 无法构造 pattern 时按 Win32 行为退成纯色：sweep 用首位色标，
            // 其余情况保持原来的白色兜底。
            if (!info->useBmp && info->data.gradientDetail && !info->data.gradientDetail->items.empty() &&
                info->data.gradientDetail->info.type == grad_sweep)
            {
                CairoColor cr(info->data.gradientDetail->items[0].cr);
                cr.a *= info->alpha;
                setColor(cr.r, cr.g, cr.b, cr.a);
            }
            else
            {
                setColor(1.0, 1.0, 1.0, 1.0);
            }
        }
    }
    break;
    default:
        ret = false;
    }
    if (outKind) *outKind = kind;
    if (outPatternObj) *outPatternObj = patternObj;
    return ret;
}

static void _ClearPathIfLeft(CGContextRef ctx) {
    if (!CGContextIsPathEmpty(ctx)) {
        CGContextBeginPath(ctx);
    }
}

// Draw the current path in ctx using the DC's brush and pen.
// Handles three cases: fill only, stroke only, or both fill and stroke.
// The caller must build the path in ctx before calling this function.
static void DrawPathFillStroke(CGContextRef ctx, HDC hdc, double wid, double hei, double x, double y)
{
    BrushKind brushKind = kBrushColor;
    void *patternObj = nullptr;
    BOOL hasBrush = ApplyBrush(hdc, (HBRUSH)hdc->brush, wid, hei, x, y, &brushKind, &patternObj);
    BOOL hasPen   = ApplyPen(hdc, (HPEN)hdc->pen,   wid, hei, x, y);
    // ApplyRop2 after ApplyBrush/ApplyPen: rop2 may override source (R2_BLACK/WHITE/NOT),
    // so it must take priority over pen/brush colors.
    ApplyRop2(ctx, hdc->rop2);

    if (hasBrush && brushKind == kBrushShading)
    {
        // Gradient fill: clip to current path, draw gradient, keep path for optional stroke.
        GradientDrawInfo *gdi = (GradientDrawInfo *)patternObj;
        CGContextSaveGState(ctx);
        CGContextClip(ctx); // consumes path, so stroke needs re-add
        if (gdi->isRadial)
            CGContextDrawRadialGradient(ctx, gdi->gradient, gdi->p0, gdi->r0, gdi->p1, gdi->r1, 0);
        else
            CGContextDrawLinearGradient(ctx, gdi->gradient, gdi->p0, gdi->p1, 0);
        CGContextRestoreGState(ctx);
        if (hasPen) {
            // Re-add path for stroke. Since we don't have it, clear it and leave stroke alone.
            // (Shading + stroke is rare; leave stroke skipped for correctness, caller expects fill anyway)
            _ClearPathIfLeft(ctx);
        }
        return;
    }

    if (hasBrush && hasPen) {
        CGContextDrawPath(ctx, kCGPathFillStroke);
    } else if (hasBrush) {
        CGContextFillPath(ctx);
    } else if (hasPen) {
        CGContextStrokePath(ctx);
    } else {
        _ClearPathIfLeft(ctx);
    }
}

// Stroke the current path in ctx using the DC's pen.
// The caller must build the path in ctx before calling this function.
static void DrawPathStroke(CGContextRef ctx, HDC hdc, double wid, double hei, double x, double y)
{
    if (ApplyPen(hdc, (HPEN)hdc->pen, wid, hei, x, y))
    {
        ApplyRop2(ctx, hdc->rop2);
        CGContextStrokePath(ctx);
    }
    else
    {
        _ClearPathIfLeft(ctx);
    }
}

// 与 cairo 后端同理（见 src/gdi/cairo/gdi.cpp 的 kDefaultFontSizePx）：Win32 的
// HDC 天生带系统字体，没调过 SelectObject 也能量出非零行高；Core Graphics 的
// 上下文没有这种默认值，什么都不选就会量出 0，SOUI 里按行高做除法的控件
// （SHexEdit::CalculatePaintingDetails）会崩。这里补上同样的默认字体语义。
static const CGFloat kDefaultFontSizePx = 12.0;

static BOOL ApplyFont(HDC hdc)
{
    CGContextRef ctx = hdc->cgCtx;
    if (hdc->hfont)
    {
        LOGFONTA *lf = (LOGFONTA *)GetGdiObjPtr(hdc->hfont);
        if (!hdc->cgCtx)
            return FALSE;
        const char *fontName = lf->lfFaceName;
        //todo: hjx: resolve non-ASCII face names to an available CG font
        CGContextSelectFont(ctx, fontName[0] ? fontName : "Helvetica", abs(lf->lfHeight), kCGEncodingMacRoman);
        return TRUE;
    }
    if (!ctx)
        return FALSE;
    CGContextSelectFont(ctx, "Helvetica", kDefaultFontSizePx, kCGEncodingMacRoman);
    return TRUE;
}

// 字体对象的解析统一收敛在 fontapi.cpp（CoreText）。只有「取字形索引」与
// 「绘制字形」用同一个 CTFont，WebKit 缓存下来的字形索引才不会在绘制时落到
// 另一个物理字体上（缺字或集合字体时尤其明显）。
CTFontRef SwinxCreateCTFontFromDC(HDC hdc);

static CTFontRef CreateCTFontFromDC(HDC hdc)
{
    return SwinxCreateCTFontFromDC(hdc);
}

static CTLineRef CreateCTLineWithDC(HDC hdc, LPCSTR str, int c, CGFloat *outAscent, CGFloat *outDescent, CGFloat *outAdvance)
{
    if (!str || c <= 0)
        return NULL;
    CTFontRef ctFont = CreateCTFontFromDC(hdc);
    if (!ctFont)
        return NULL;
    LOGFONTA *lf = hdc->hfont ? (LOGFONTA *)GetGdiObjPtr(hdc->hfont) : NULL;
    CairoColor crText(hdc->crText);
    CGColorRef textColor = CGColorCreateGenericRGB(crText.r, crText.g, crText.b, crText.a);
    CFMutableDictionaryRef attrs = CFDictionaryCreateMutable(NULL, 4, NULL, NULL);
    CFDictionarySetValue(attrs, kCTFontAttributeName, ctFont);
    CFDictionarySetValue(attrs, kCTForegroundColorAttributeName, textColor);
    if (lf && lf->lfUnderline)
    {
        int style = kCTUnderlineStyleSingle;
        CFNumberRef underlineVal = CFNumberCreate(NULL, kCFNumberIntType, &style);
        CFDictionarySetValue(attrs, kCTUnderlineStyleAttributeName, underlineVal);
        CFRelease(underlineVal);
    }
    if (lf && lf->lfStrikeOut)
    {
        int style = kCTUnderlineStyleSingle;
        CFNumberRef strikeVal = CFNumberCreate(NULL, kCFNumberIntType, &style);
        CFDictionarySetValue(attrs, kCTStrikethroughStyleAttributeName, strikeVal);
        CFRelease(strikeVal);
    }
    CFStringRef cfStr = CFStringCreateWithBytes(NULL, (const UInt8 *)str, c, kCFStringEncodingUTF8, false);
    CFAttributedStringRef attrStr = CFAttributedStringCreate(NULL, cfStr, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(attrStr);
    if (line && (outAscent || outDescent || outAdvance))
    {
        // 注意：必须使用字体级 ascent/descent（CTFontGetAscent/CTFontGetDescent），
        // 而非 CTLineGetTypographicBounds 返回的行级 ascent。
        //
        // 原因：CTLineDraw 渲染 glyph 时，glyph 位置基于字体坐标系，glyph 顶部
        // 到基线的距离是"字体设计 ascent"（包含 internal leading）。
        // CTLineGetTypographicBounds 返回的 ascent 是行级（line 中所有 run 的
        // 实际字形 ascent 的最大值），通常比字体 ascent 小。
        //
        // 如果用行级 ascent 计算 drawY = top + line_ascent，则基线偏上，
        // CTLineDraw 实际把字符顶部画到 drawY - font_ascent < top，
        // 导致文字显示偏上（超过 pRect->top 边界）。
        //
        // 用字体级 ascent 计算 drawY = top + font_ascent 时，基线在
        // top + font_ascent，字符顶部在 top，正好对齐。
        CGFloat a = CTFontGetAscent(ctFont);
        CGFloat d = CTFontGetDescent(ctFont);
        CGFloat adv = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
        if (outAscent) *outAscent = a;
        if (outDescent) *outDescent = d;
        if (outAdvance) *outAdvance = adv;
    }
    CFRelease(attrStr);
    CFRelease(cfStr);
    CFRelease(attrs);
    CFRelease(textColor);
    CFRelease(ctFont);
    return line;
}

// 一条已 shaping 的文本行及其字体度量。单行绘制入口可以复用调用方量好的这份
// 结果，避免"先量一遍、再为绘制 shape 一遍"。
struct CTLineMetrics
{
    CTLineRef line;
    CGFloat ascent;
    CGFloat descent;
    CGFloat advance;
};

static CTLineMetrics MeasureCTLine(HDC hdc, LPCSTR str, int c)
{
    CTLineMetrics m;
    m.ascent = 0;
    m.descent = 0;
    m.advance = 0;
    m.line = CreateCTLineWithDC(hdc, str, c, &m.ascent, &m.descent, &m.advance);
    return m;
}

static void ReleaseCTLineMetrics(CTLineMetrics &m)
{
    if (m.line)
        CFRelease(m.line);
    m.line = NULL;
}

// 由一条已 shape 的 CTLine 反推逐 UTF-8 字节的累计宽度，语义对齐 cairo 后端的
// cairo_text_extents2_ex：多字节字符的每个字节共用该字符的右边界（相对行首）。
// 与 GetTextExtentPoint32A 一样按截断取整（GDI 的整数宽度语义），这样
// GetTextExtentExPointA 写出的 lpnDx 末项与 psizl->cx 始终一致。
//
// CoreText 的行内偏移按 UTF-16 索引给出（CFString 单位），这里先把 UTF-8 字节
// 映射到所属字符的 UTF-16 索引，再用 CTRun 的 glyph 位置回填字符右边界。全部
// 只需一次 shaping：原来每个字符建一次 CTLine，而每次创建都要走 CTFont 缓存锁
// 并新建 CGColor/CFDictionary/CFString/CTAttributedString，固定开销远大于度量。
// 反向 run（RTL）按单 glyph 单字符近似，与旧的逐字累加实现同为 LTR 假设。
static void ComputeByteCumulativeWidths(CTLineRef line, LPCSTR str, int c, CGFloat totalAdv,
                                        std::vector<int> &byteWid)
{
    byteWid.assign(c > 0 ? (size_t)c : (size_t)0, 0);
    if (!line || c <= 0)
        return;

    // UTF-8 字节 → 所属字符在 CFString 里的 UTF-16 起始索引
    std::vector<int> byteToU16((size_t)c);
    int u16Len = 0;
    for (int i = 0; i < c;)
    {
        int chLen = (int)swinx::UTF8CharLength((unsigned char)str[i]);
        if (chLen > c - i)
            chLen = c - i;
        for (int j = 0; j < chLen; j++)
            byteToU16[i + j] = u16Len;
        u16Len += (chLen == 4) ? 2 : 1; // 补充平面在 CFString 里占代理对
        i += chLen;
    }

    // 字符右边界；没有被任何 glyph 覆盖的索引（空簇、尾随组合符）退化为整行宽度，
    // 保证"最后一个字符的右边界 == 行宽"。
    std::vector<double> u16EndX((size_t)u16Len + 1, (double)totalAdv);
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    CFIndex nRuns = runs ? CFArrayGetCount(runs) : 0;
    for (CFIndex r = 0; r < nRuns; r++)
    {
        CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, r);
        CFIndex nGlyphs = CTRunGetGlyphCount(run);
        if (nGlyphs <= 0)
            continue;
        std::vector<CGPoint> positions((size_t)nGlyphs);
        std::vector<CGSize> advances((size_t)nGlyphs);
        std::vector<CFIndex> indices((size_t)nGlyphs);
        CFRange all = CFRangeMake(0, nGlyphs);
        CTRunGetPositions(run, all, &positions[0]);
        CTRunGetAdvances(run, all, &advances[0]);
        CTRunGetStringIndices(run, all, &indices[0]);
        CFRange strRange = CTRunGetStringRange(run);
        for (CFIndex g = 0; g < nGlyphs; g++)
        {
            // 一个 glyph 覆盖的字符区间 = [本 glyph 起始索引, 下一个 glyph 起始索引)
            CFIndex begin = indices[g];
            CFIndex end = (g + 1 < nGlyphs) ? indices[g + 1] : strRange.location + strRange.length;
            if (end <= begin)
                end = begin + 1;
            double endX = positions[g].x + advances[g].width;
            for (CFIndex k = begin; k < end && k < u16Len; k++)
                u16EndX[(size_t)k] = endX;
        }
    }

    for (int i = 0; i < c; i++)
        byteWid[(size_t)i] = (int)u16EndX[(size_t)byteToU16[(size_t)i]];
}

// 一次 shaping，附带逐字节累计宽度（见 ComputeByteCumulativeWidths）。
static CTLineRef CreateCTLineWithDCOffsets(HDC hdc, LPCSTR str, int c, CGFloat *outAscent,
                                           CGFloat *outDescent, CGFloat *outAdvance,
                                           std::vector<int> &byteWid)
{
    CTLineRef line = CreateCTLineWithDC(hdc, str, c, outAscent, outDescent, outAdvance);
    if (!line)
    {
        byteWid.clear();
        return NULL;
    }
    CGFloat totalAdv = outAdvance ? *outAdvance : CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    ComputeByteCumulativeWidths(line, str, c, totalAdv, byteWid);
    return line;
}

static void AppleClipToRect(CGContextRef ctx, const RECT &rc)
{
    CGContextClipToRect(ctx, CGRectMake(rc.left, rc.top,
                                        rc.right - rc.left,
                                        rc.bottom - rc.top));
}

/* Apple 后端 clip 语义（与 cairo / skia 后端同口径）：
 * CGContextClipToRects 对多矩形是【精确裁剪】——像素级验证：环形 clip 的
 * bbox 覆盖中心，但中心空洞不会被画上。CGContextGetClipBoundingBox 只回报
 * 包围盒，因此不能拿它当"CG 真裁剪 = bbox"的证据（这正是此前误判之处）。
 *
 * 真正的 BUG 来自两侧口径分叉：CG 按精确 region 裁剪，GetClipRgn 却报 bbox，
 * SOUI 用 bbox 判断 item 可见 → 空洞里的行被画 → CG 精确裁剪把文字切掉。
 * 修复：CG 裁剪与 GetClipRgn 共用【同一份精确记账 hClipRgn】，所有 clip 操作
 * 都走"读当前 → 布尔算完整结果 → 一次性 ApplyRegion(精确) → 记账=结果"，
 * 不留任何 CG 与记账分头更新的分支（ApplyRegionIntersect 已移除）。 */
static void ApplyRegion(CGContextRef ctx, HRGN hRgn)
{
    CGContextResetClip(ctx);
    if (!hRgn)
        return; // NULL region: remove clipping entirely (SelectClipRgn(hdc,NULL))
    DWORD dwCount = GetRegionData(hRgn, 0, nullptr);
    if (dwCount == 0)
    {
        // NULL/empty region: clip everything out.
        CGContextClipToRect(ctx, CGRectMake(0, 0, 0, 0));
        return;
    }
    RGNDATA *pData = (RGNDATA *)malloc(dwCount);
    GetRegionData(hRgn, dwCount, pData);
    /* 决定性 bug：在 macOS/iOS 上 CGContextClipToRects(ctx, rects, 0) 不是
     * "空裁剪"，而是"无裁剪(全集)"(Swift 像素测试证实：中心像素被画上红色)。
     * 空 region(nCount==0) 必须显式用零面积矩形把一切都裁掉，否则 CG 真裁剪
     * 变全集、记账却是空 region —— 两侧分叉，SOUI 按记账把行判不可见/可见
     * 后被 CG 切掉，表现为整行文字消失。RGN_DIFF(滚动条 hover 的边框减去
     * 覆盖矩形)正好会产生空 region，是本次 BUG 的直接触发点。 */
    if (pData->rdh.nCount == 0)
    {
        CGContextClipToRect(ctx, CGRectMake(0, 0, 0, 0));
        free(pData);
        return;
    }
    RECT *pRc = (RECT *)pData->Buffer;
    CGRect *rects = (CGRect *)malloc(sizeof(CGRect) * pData->rdh.nCount);
    for (UINT i = 0; i < pData->rdh.nCount; i++)
    {
        rects[i] = CGRectMake(pRc->left, pRc->top,
                              pRc->right - pRc->left, pRc->bottom - pRc->top);
        pRc++;
    }
    CGContextClipToRects(ctx, rects, pData->rdh.nCount);
    free(rects);
    free(pData);
}

/* ---- 精确 clip 记账（与 cairo 后端同口径）--------------------------------
 * CGContextGetClipBoundingBox 只给包围盒，非矩形脏区（滚动条 hover 的局部
 * 失效）时 bbox 覆盖空洞：SOsrPanel::Draw 先 OffsetViewportOrg 到 item 再
 * GetClipRegion，用 item 相对坐标 RectInRegion 会把空洞里的行误判为可见，
 * 而 CG 真裁剪仍把行内容切掉 —— 整行文字消失(仅 macOS，Windows/Linux 正常)。
 * 因此自己记一份精确 region，存**当前逻辑坐标**：
 *   - 设 clip 时原样保存传入的逻辑 region；
 *   - 视口平移时按 (-dx,-dy) 平移，与 CG bbox 的自动跟随保持一致；
 *   - GetClipRgn 从记账直接导出(逻辑坐标)，GetClipBox 仍用 CG bbox。
 */
static HRGN appleClipCopy(HRGN src)
{
    HRGN dst = CreateRectRgn(0, 0, 0, 0);
    if (src)
        CombineRgn(dst, src, NULL, RGN_COPY);
    return dst;
}

/* 记账 region 在当前逻辑坐标下平移 (dx,dy)。 */
static void appleClipOffset(HDC hdc, int dx, int dy)
{
    if (!hdc->hClipRgn || (dx == 0 && dy == 0))
        return;
    HRGN moved = CreateRectRgn(0, 0, 0, 0);
    CombineRgn(moved, hdc->hClipRgn, NULL, RGN_COPY);
    OffsetRgn(moved, dx, dy);
    DeleteObject(hdc->hClipRgn);
    hdc->hClipRgn = moved;
}

static inline CGAffineTransform calc_total(HDC hdc);

// Clip coordinate-space contract of this backend (mirrors the cairo backend):
// the clip API works in the CURRENT LOGICAL space, not raw device space.
// Real Win32 GDI keeps SelectClipRgn/ExtSelectClipRgn/GetClipRgn regions in
// raw device coordinates (verified empirically on Windows), and SOUI's
// Windows render layer compensates by offsetting rects/regions with its
// mirrored m_ptOrg. SOUI's Linux/macOS render layer performs NO such
// compensation, so this backend must interpret pushed rects/regions in the
// current logical space (the CG CTM composes worldMtx + ptOrigin, see
// calc_total) and report GetClipRgn/GetClipBox in that same space. With an
// identity transform this coincides with Win32 device coordinates. Getting
// this wrong blanks every org-offset item panel (mc list controls blank).

HPEN ExtCreatePen(DWORD iPenStyle, DWORD cWidth, const LOGBRUSH *plbrush, DWORD cStyle, const DWORD *pstyle)
{
    if (!plbrush)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    // BS_NULL/BS_HOLLOW: create a null pen
    if (plbrush->lbStyle == BS_NULL || plbrush->lbStyle == BS_HOLLOW)
    {
        return CreatePen(PS_NULL, cWidth, plbrush->lbColor);
    }
    // BS_SOLID with no custom dash: use CreatePen with the style from iPenStyle
    if(plbrush->lbStyle == BS_SOLID && cStyle==0){
        return CreatePen(iPenStyle & PS_STYLE_MASK, cWidth, plbrush->lbColor);
    }
    if (plbrush->lbStyle == BS_PATTERN || plbrush->lbStyle == BS_BRUSH)
    {
        if ((iPenStyle & PS_TYPE_MASK) != PS_GEOMETRIC || !plbrush->lbHatch)
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return 0;
        }
    }
    LOGPENEX *lpex = new LOGPENEX;
    lpex->lopnColor = plbrush->lbColor;
    lpex->lopnWidth.x = cWidth;
    // Preserve endcap, join, and type from iPenStyle; use PS_USERSTYLE as style marker for LOGPENEX detection
    lpex->lopnStyle = (iPenStyle & ~PS_STYLE_MASK) | PS_USERSTYLE;
    if (plbrush->lbStyle == BS_PATTERN)
    {
        // Handle PS_PATTERN by creating a pattern brush
        HBITMAP hPatternBmp = (HBITMAP)plbrush->lbHatch;
        // Create a pattern brush from the bitmap
        HBRUSH hPatternBrush = CreatePatternBrush(hPatternBmp);
        if (!hPatternBrush)
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            delete lpex;
            return 0;
        }
        // Store the pattern brush
        lpex->patternBrush = hPatternBrush;
    }
    else if (plbrush->lbStyle == BS_BRUSH)
    {
        lpex->patternBrush = (HBRUSH)RefGdiObj((HBRUSH)plbrush->lbHatch);
    }
    else
    {
        // BS_SOLID with custom dash, or other styles with user-defined dash pattern
        assert(cStyle > 0 && pstyle);
        lpex->dash.resize(cStyle);
        for (DWORD i = 0; i < cStyle; i++)
        {
            lpex->dash[i] = pstyle[i];
        }
    }

    return (HPEN)InitGdiObj(OBJ_PEN, lpex);
}

int GetObjectW(HGDIOBJ h, int c, LPVOID pv)
{
    if (h && ToGdiHandle(h)->type == OBJ_FONT)
    {
        if (c < sizeof(LOGFONTW))
            return 0;
        LOGFONTA lf;
        GetObjectA(h, sizeof(lf), &lf);
        LOGFONTW *lfw = (LOGFONTW *)pv;
        memcpy(lfw, &lf, FIELD_OFFSET(LOGFONTW, lfFaceName));
        MultiByteToWideChar(CP_UTF8, 0, lf.lfFaceName, -1, lfw->lfFaceName, LF_FACESIZE);
        return c;
    }
    else
    {
        return GetObjectA(h, c, pv);
    }
}

int GetObjectA(HGDIOBJ h, int c, LPVOID pv)
{
    if (!h || !ToGdiHandle(h)->ptr)
        return 0;
    int ret = 0;
    switch (ToGdiHandle(h)->type)
    {
    case OBJ_BITMAP:
        if (c >= sizeof(BITMAP))
        {
            BITMAP *bm = (BITMAP *)pv;
            GdiBitmap *pixmap = (GdiBitmap *)ToGdiHandle(h)->ptr;
            int fmt = pixmap->format;
            if (fmt == GDI_BMP_INVALID)
                return 0;
            bm->bmWidth = pixmap->width;
            bm->bmHeight = pixmap->height;
            bm->bmPlanes = 1;
            switch (fmt)
            {
            case GDI_BMP_A1:
                bm->bmBitsPixel = 1;
                break;
            case GDI_BMP_ARGB32:
                bm->bmBitsPixel = 32;
                break;
            case GDI_BMP_RGB24:
                bm->bmBitsPixel = 24;
                break;
            default:
                assert(0);
                break;
            }

            bm->bmWidthBytes = ((bm->bmWidth * bm->bmBitsPixel) / 8 + 3) / 4 * 4;
            bm->bmType = BI_RGB;
            bm->bmBits = pixmap->data;
            ret = sizeof(BITMAP);
        }
        break;
    case OBJ_FONT:
        if (c >= sizeof(LOGFONTA))
        {
            ret = sizeof(LOGFONTA);
            memcpy(pv, ToGdiHandle(h)->ptr, ret);
        }
        break;
    case OBJ_PEN:
        if (c >= sizeof(LOGPEN))
        {
            ret = sizeof(LOGPEN);
            memcpy(pv, ToGdiHandle(h)->ptr, ret);
        }
        break;
    case OBJ_BRUSH:
        if (c >= sizeof(LOGBRUSH))
        {
            ret = sizeof(LOGBRUSH);
            memcpy(pv, ToGdiHandle(h)->ptr, ret);
        }
        break;
    }
    return ret;
}

HPEN CreatePen(int iStyle, int cWidth, COLORREF color)
{
    LOGPEN logPen = { (UINT)iStyle, { cWidth, 0 }, color };
    return CreatePenIndirect(&logPen);
}

HPEN CreatePenIndirect(const LOGPEN *plpen)
{
    LOGPEN *pData = new LOGPEN;
    memcpy(pData, plpen, sizeof(LOGPEN));
    assert((plpen->lopnStyle & PS_STYLE_MASK) != PS_USERSTYLE); // PS_USERSTYLE should be created by ExtCreatePen
    return (HPEN)InitGdiObj(OBJ_PEN, pData);
}

HFONT CreateFontIndirectA(const LOGFONTA *lplf)
{
    LOGFONTA *plog = new LOGFONTA;
    memcpy(plog, lplf, sizeof(LOGFONTA));
    return (HFONT)InitGdiObj(OBJ_FONT, plog);
}

HFONT CreateFontIndirectW(CONST LOGFONTW *lplf)
{
    LOGFONTA lf;
    memcpy(&lf, lplf, FIELD_OFFSET(LOGFONTA, lfFaceName));
    WideCharToMultiByte(CP_UTF8, 0, lplf->lfFaceName, -1, lf.lfFaceName, LF_FACESIZE, nullptr, nullptr);
    return CreateFontIndirectA(&lf);
}

HFONT CreateFontA(int cHeight, int cWidth, int cEscapement, int cOrientation, int cWeight, DWORD bItalic, DWORD bUnderline, DWORD bStrikeOut, DWORD iCharSet, DWORD iOutPrecision, DWORD iClipPrecision, DWORD iQuality, DWORD iPitchAndFamily, LPCSTR pszFaceName)
{
    LOGFONTA lf;
    lf.lfCharSet = iCharSet;
    lf.lfHeight = cHeight;
    lf.lfWidth = cWidth;
    lf.lfEscapement = cEscapement;
    lf.lfOrientation = cOrientation;
    lf.lfWeight = cWeight;
    lf.lfItalic = bItalic;
    lf.lfUnderline = bUnderline;
    lf.lfStrikeOut = bStrikeOut;
    lf.lfClipPrecision = iClipPrecision;
    lf.lfOutPrecision = iOutPrecision;
    lf.lfQuality = iQuality;
    lf.lfPitchAndFamily = iPitchAndFamily;
    strcpy_s(lf.lfFaceName, ARRAYSIZE(lf.lfFaceName), pszFaceName);
    return CreateFontIndirectA(&lf);
}

HFONT CreateFontW(int cHeight, int cWidth, int cEscapement, int cOrientation, int cWeight, DWORD bItalic, DWORD bUnderline, DWORD bStrikeOut, DWORD iCharSet, DWORD iOutPrecision, DWORD iClipPrecision, DWORD iQuality, DWORD iPitchAndFamily, LPCWSTR pszFaceName)
{
    char facename[LF_FACESIZE];
    if (WideCharToMultiByte(CP_UTF8, 0, pszFaceName, -1, facename, LF_FACESIZE, nullptr, nullptr) == 0)
        return 0;
    return CreateFontA(cHeight, cWidth, cEscapement, cOrientation, cWeight, bItalic, bUnderline, bStrikeOut, iCharSet, iOutPrecision, iClipPrecision, iQuality, iPitchAndFamily, facename);
}

/* ---- packed DIB 的定位辅助 ----
 *
 * packed DIB 是"BITMAPINFOHEADER + 调色板 + 像素"三段拼在一条内存里，中间两段
 * 都不定长，所以像素起点只能算、不能按声明形状数。 */

static int DibStride(int width, int bitCount)
{
    /* 每行向上取到 DWORD 对齐。不能写成 width * bitCount / 8：整数除法会先把
     * 不满一字节的位丢掉，1bpp 宽 5 会算出 stride 0，4bpp 宽 1 也一样。 */
    return (int)(((long long)width * bitCount + 31) / 32 * 4);
}

static const VOID *PackedDIBBits(const VOID *lpPackedDIB)
{
    const BITMAPINFO *pInfo = (const BITMAPINFO *)lpPackedDIB;
    DWORD headerSize = pInfo->bmiHeader.biSize;
    /* biSize 可以大于 BITMAPINFOHEADER（BITMAPV4/V5HEADER 也带 bmiHeader 这几项），
     * 像素起点跟着头自己声明的长度走，不跟 sizeof。 */
    if (headerSize < sizeof(BITMAPINFOHEADER))
        return nullptr;

    /* 调色板项数：biClrUsed 非 0 时就是它（>8bpp 也可能带优化调色板），
     * 否则 1/4/8bpp 是 2^biBitCount，更高位深没有调色板。 */
    DWORD colors = pInfo->bmiHeader.biClrUsed;
    if (colors == 0 && pInfo->bmiHeader.biBitCount <= 8)
        colors = 1u << pInfo->bmiHeader.biBitCount;

    return (const BYTE *)lpPackedDIB + headerSize + colors * sizeof(RGBQUAD);
}

/* swinx 的位图存储一律顶行在前；DIB 的 biHeight > 0 表示底行在前，需要倒序。
 * 返回的指针在需要倒序时指向 scratch（调用方负责让它活到用完之后）。 */
static const VOID *DibSourceRows(const VOID *pjBits, int absHeight, int stride, int height, std::vector<BYTE> &scratch)
{
    if (!pjBits || height < 0 || absHeight <= 1)
        return pjBits;

    scratch.resize((size_t)stride * absHeight);
    for (int y = 0; y < absHeight; y++)
        memcpy(&scratch[(size_t)y * stride],
               (const BYTE *)pjBits + (size_t)(absHeight - 1 - y) * stride,
               stride);
    return scratch.data();
}

HBITMAP CreateDIBitmap(HDC hdc, const BITMAPINFOHEADER *pbmih __attribute__((unused)), DWORD flInit __attribute__((unused)), const VOID *pjBits, const BITMAPINFO *pbmi, UINT iUsage)
{
    if (iUsage != DIB_RGB_COLORS || !pbmi)
        return nullptr;

    int width = (int)pbmi->bmiHeader.biWidth;
    int height = (int)pbmi->bmiHeader.biHeight;
    int absHeight = height < 0 ? -height : height;
    if (width <= 0 || absHeight <= 0)
        return nullptr;

    HBITMAP bmp = CreateDIBSection(hdc, pbmi, 0, nullptr, 0, 0);
    if (!bmp)
        return nullptr;

    int stride = DibStride(width, pbmi->bmiHeader.biBitCount);
    std::vector<BYTE> scratch;
    const VOID *src = DibSourceRows(pjBits, absHeight, stride, height, scratch);
    if (!UpdateDIBPixmap(bmp, width, absHeight, pbmi->bmiHeader.biBitCount, stride, src))
    {
        DeleteObject(bmp);
        return nullptr;
    }
    return bmp;
}

HBRUSH CreateDIBPatternBrush(HGLOBAL h, UINT iUsage)
{
    /* 16 位遗留 API：参数不是指针，而是"装着 packed DIB 的全局内存块"。
     * h 为空时不能直接交给 GlobalLock —— swinx 的 LocalLock 把低位为 0 的句柄
     * 当成固定内存指针，走指针分支会解引用它（`*p |= 0`），NULL 上就是崩溃。 */
    if (!h)
        return nullptr;

    const VOID *lpPackedDIB = GlobalLock(h);
    if (!lpPackedDIB)
        return nullptr;

    /* CreateDIBPatternBrushPt 会把像素复制进自己的 DIBSection
     * （见 CreateDIBitmap → UpdateDIBPixmap），画刷并不引用这块内存，
     * 所以 lock 之后必须解锁：Win32 上还带着 lock 的块 GlobalFree 会失败。 */
    HBRUSH ret = CreateDIBPatternBrushPt(lpPackedDIB, iUsage);
    GlobalUnlock(h);
    return ret;
}

HBRUSH CreateDIBPatternBrushPt(const VOID *lpPackedDIB, UINT iUsage)
{
    if (!lpPackedDIB)
        return nullptr;

    /* 像素不从 lpPackedDIB + 1 开始：BITMAPINFO 是"头 + 一个调色板项"的声明形状，
     * sizeof 出来 44 字节。但 24/32bpp 的 packed DIB 根本没有调色板，像素正好从
     * biSize(40) 就开始 —— 按 pInfo + 1 取会整体后移 4 字节并在末尾越界读一笔。
     * 8bpp 差得更远：正确的调色板是 256 项，起点在 1064 而不是 44。 */
    const VOID *pBits = PackedDIBBits(lpPackedDIB);
    if (!pBits)
        return nullptr;

    const BITMAPINFO *pInfo = (const BITMAPINFO *)lpPackedDIB;
    HBITMAP bmp = CreateDIBitmap(nullptr, &pInfo->bmiHeader, 1, pBits, pInfo, iUsage);
    if (!bmp)
    {
        return nullptr;
    }
    HBRUSH ret = CreatePatternBrush(bmp);
    DeleteObject(bmp);
    return ret;
}

HBRUSH CreatePatternBrush(HBITMAP bmp)
{
    return CreatePatternBrush2(bmp, kTileMode_Repeat);
}

HBRUSH CreatePatternBrush2(HBITMAP bmp, TILEMODE tileMode)
{
    if (!bmp)
        return nullptr;
    LOGBRUSH *plog = new LOGBRUSH;
    plog->lbStyle = BS_PATTERN;
    PatternInfo *info = new PatternInfo;
    info->alpha = 1.0;
    info->useBmp = TRUE;
    info->data.bmp = (HBITMAP)RefGdiObj(bmp);
    info->tileMode = tileMode;
    plog->lbHatch = (UINT_PTR)info;
    return (HBRUSH)InitGdiObj(OBJ_BRUSH, plog);
}

HBRUSH CreateGradientBrush(const GRADIENTITEM *pGradients, int nCount, const GRADIENTINFO *grad_info, BYTE byAlpha, TILEMODE tileMode)
{
    LOGBRUSH *plog = new LOGBRUSH;
    plog->lbStyle = BS_PATTERN;
    PatternInfo *info = new PatternInfo;
    info->alpha = 1.0 * byAlpha / 255.0;
    info->useBmp = FALSE;
    info->tileMode = tileMode;
    info->data.gradientDetail = new GradientDetail;
    info->data.gradientDetail->info = *grad_info;
    info->data.gradientDetail->items.resize(nCount);
    memcpy(info->data.gradientDetail->items.data(), pGradients, nCount * sizeof(GRADIENTITEM));
    plog->lbHatch = (UINT_PTR)info;
    return (HBRUSH)InitGdiObj(OBJ_BRUSH, plog);
}

HBRUSH CreateSolidBrush(COLORREF color)
{
    LOGBRUSH *plog = new LOGBRUSH;
    plog->lbStyle = BS_SOLID;
    plog->lbColor = color;
    return (HBRUSH)InitGdiObj(OBJ_BRUSH, plog);
}

HBITMAP CreateDIBSection(HDC hdc, const BITMAPINFO *lpbmi, UINT usage, VOID **ppvBits, HANDLE hSection, DWORD offset)
{
    int fmt = GDI_BMP_INVALID;
    switch (lpbmi->bmiHeader.biBitCount)
    {
    case 1:
        fmt = GDI_BMP_A1;
        break;
    case 32:
        fmt = GDI_BMP_ARGB32;
        break;
    case 24:
        fmt = GDI_BMP_RGB24;
        break;
    }
    if (fmt == GDI_BMP_INVALID)
        return 0;
    GdiBitmap *ret = GdiBitmapCreate(lpbmi->bmiHeader.biWidth, abs(lpbmi->bmiHeader.biHeight), fmt);
    if (!ret)
        return 0;
    if (ppvBits)
    {
        *ppvBits = ret->data;
    }
    return (HBITMAP)InitGdiObj(OBJ_BITMAP, ret);
}

HBITMAP CreateDIBSectionEx(int bitsPixel, int wid,int hei,int stride, VOID *pvBits){
    int fmt = GDI_BMP_INVALID;
    switch (bitsPixel)
    {
    case 1:
        fmt = GDI_BMP_A1;
        break;
    case 32:
        fmt = GDI_BMP_ARGB32;
        break;
    case 24:
        fmt = GDI_BMP_RGB24;
        break;
    }
    if (fmt == GDI_BMP_INVALID)
        return 0;
    GdiBitmap *ret = GdiBitmapCreateForData((unsigned char*)pvBits, wid, hei, stride, fmt);
    if (!ret)
        return 0;
    return (HBITMAP)InitGdiObj(OBJ_BITMAP, ret);
}

BOOL UpdateDIBPixmap(HBITMAP bmp, int wid, int hei, int bitsPixel, int stride, CONST VOID *pjBits)
{
    BITMAP bm = { 0 };
    GetObject(bmp, sizeof(bm), &bm);
    if (!bm.bmBits)
        return FALSE;
    /* 位图存储高度恒为正，只有调用方传进来的 DIB 头可能是负的（top-down）。 */
    int absHei = hei < 0 ? -hei : hei;
    if (bm.bmWidth != wid || bm.bmHeight != absHei || bm.bmBitsPixel != bitsPixel)
        return FALSE;
    int surfaceStride = ((GdiBitmap *)GetGdiObjPtr(bmp))->stride;
    if (pjBits)
    {
        if (stride == surfaceStride)
            memcpy(bm.bmBits, pjBits, absHei * stride);
        else
        {
            char *src = (char *)pjBits;
            char *dst = (char *)bm.bmBits;
            int fmt = ((GdiBitmap *)GetGdiObjPtr(bmp))->format;
            if (bitsPixel == 24 && fmt == GDI_BMP_RGB24)
            {
                for (int i = 0; i < absHei; i++)
                {
                    char *lsrc = src;
                    char *ldst = dst;
                    for (int j = 0; j < wid; j++)
                    {
                        memcpy(ldst, lsrc, 3);
                        ldst += 4;
                        lsrc += 3;
                    }
                    dst += surfaceStride;
                    src += stride;
                }
            }
            else if (bitsPixel == 1 && fmt == GDI_BMP_A1)
            {
                // copy from kimi
                for (int y = 0; y < absHei; y++)
                {
                    for (int x = 0; x < wid; x++)
                    {
                        /* 源行宽是 DIB 的 stride（DWORD 对齐），不是 (wid+7)/8：
                         * 两者只在宽度是 32 的倍数时才相等。 */
                        int bitmap_index = (y * stride + (x / 8));
                        int bmp_index = (y * surfaceStride + (x / 8));
                        uint8_t bitmap_bit = (src[bitmap_index] >> (7 - (x % 8))) & 1;

                        if (bitmap_bit)
                        {
                            dst[bmp_index] |= (1 << (7 - (x % 8)));
                        }
                        else
                        {
                            dst[bmp_index] &= ~(1 << (7 - (x % 8)));
                        }
                    }
                }
            }
            else
            {
                SLOG_STMW() << "invalid pixel map";
            }
        }
    }
    else
        memset(bm.bmBits, 0, absHei * surfaceStride);
    MarkPixmapDirty(bmp);
    return TRUE;
}

void MarkPixmapDirty(HBITMAP bmp)
{
    if (bmp && ToGdiHandle(bmp)->type == OBJ_BITMAP)
    {
        GdiBitmap *surf = (GdiBitmap *)GetGdiObjPtr(bmp);
        if (surf)
            surf->markDirty();
    }
}

HDC CreateCompatibleDC(HDC hdc)
{
    HWND hwnd = 0;
    SConnection *conn = nullptr;
    if (hdc == 0)
    {
        conn = SConnMgr::instance()->getConnection();
        if (!conn)
            return nullptr;

        hwnd = conn->GetScreenWindow();
    }
    else
    {
        hwnd = hdc->hwnd;
        tid_t tid = GetWindowThreadProcessId(hwnd, nullptr);
        conn = SConnMgr::instance()->getConnection(tid);
        if (!conn)
            return nullptr;
    }
    HDC ret = new _SDC(hwnd);
    SelectObject(ret, conn->GetDesktopBitmap());
    return ret;
}

BOOL DeleteDC(HDC hdc)
{
    delete hdc;
    return TRUE;
}

int WINAPI GetBkMode(HDC hdc)
{
    return hdc->bkMode;
}

int SetBkMode(HDC hdc, int mode)
{
    int ret = hdc->bkMode;
    hdc->bkMode = mode;
    return ret;
}

int SetGraphicsMode(HDC hdc, int iMode)
{
    // Windows 对 NULL / 无效 HDC 的语义：返回 0 并置 ERROR_INVALID_HANDLE，不解引用。
    // WebKit 的 GraphicsContextPlatformPrivate::syncContext() 在 ImageBuffer（cairo
    // image surface，不是 win32 surface）上调用 cairo_win32_surface_get_dc() 会得到
    // NULL，随后仍会调 SetGraphicsMode(NULL, GM_ADVANCED)。Windows 上这只是静默失败，
    // 这里必须保持一致，否则直接解引用空指针崩溃。
    if (!hdc)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return 0;
    }
    // GM_ADVANCED / GM_COMPATIBLE 只影响 SetWorldTransform 是否被接受。本后端的
    // worldMtx 始终直接合成进 CG 的 CTM（见 calc_total/update_transform），两种
    // 模式下的绘制结果一致，所以这里只记录模式并返回旧值——但必须成功返回，
    // 否则 cairo 的 _get_global_font_dc() 会认为 DC 不可用而丢弃它（并留下悬空
    // 的静态 DC 句柄），后续所有 win32 scaled font 创建都会在已释放的 DC 上操作。
    if (iMode != GM_COMPATIBLE && iMode != GM_ADVANCED)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    int old = hdc->graphicsMode;
    hdc->graphicsMode = iMode;
    return old;
}

int GetGraphicsMode(HDC hdc)
{
    return hdc->graphicsMode;
}

int SetMapMode(HDC hdc, int iMode)
{
    // 只有 MM_TEXT（逻辑单位 = 设备像素）有意义，其余映射模式一律忽略。
    if (iMode != MM_TEXT)
        return 0;
    return MM_TEXT;
}

int GetMapMode(HDC hdc)
{
    return MM_TEXT;
}

BOOL GdiFlush(void)
{
    // CoreGraphics 的绘制是同步的，没有需要冲刷的队列。
    return TRUE;
}

int ExtEscape(HDC hdc, int nEscape, int cbInput, LPCSTR lpszInData, int cbOutput, LPSTR lpszOutData)
{
    // swinx 没有打印机转义通道：任何转义请求都按「不支持」返回。
    (void)hdc;
    (void)nEscape;
    (void)cbInput;
    (void)lpszInData;
    (void)cbOutput;
    (void)lpszOutData;
    return 0;
}

HBITMAP CreateCompatibleBitmap(HDC hdc, int cx, int cy)
{
    BITMAPINFO bmi;
    bmi.bmiHeader.biBitCount = 32; // todo:hjx
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biWidth = cx;
    bmi.bmiHeader.biHeight = cy;
    return CreateDIBSection(hdc, &bmi, 0, nullptr, 0, 0);
}

HGDIOBJ SelectObject(HDC hdc, HGDIOBJ h)
{
    HGDIOBJ ret = 0;
    assert(h);
    switch (ToGdiHandle(h)->type)
    {
    case OBJ_PEN:
    {
        ret = hdc->pen;
        hdc->pen = (HPEN)h;
        break;
    }
    case OBJ_BRUSH:
    {
        ret = hdc->brush;
        hdc->brush = (HBRUSH)h;
        break;
    }
    case OBJ_FONT:
    {
        ret = hdc->hfont;
        hdc->hfont = (HFONT)h;
        SwinxMetaFileRecordFont(hdc, h); // EMF 录制 DC 上记录本次选入的字体
        break;
    }
    case OBJ_BITMAP:
    {
        if (h == hdc->bmp)
            break;
        ret = hdc->bmp;
        if (hdc->cgCtx && hdc->cgCtxOwned)
        {
            CGContextRelease(hdc->cgCtx);
            hdc->cgCtx = nullptr;
            hdc->cgCtxOwned = FALSE;
            // 新 CGContext 一定没有旧 context 的 clip；精确记账必须同步清空，
            // 否则 GetClipRgn 会报出上一张位图遗留的 region，SOUI 据此把当前
            // 整页 item 判为不可见 -> 列表整块空白。
            if (hdc->hClipRgn)
            {
                DeleteObject(hdc->hClipRgn);
                hdc->hClipRgn = NULL;
            }
            // CGBitmapContext 可能已绘制到旧 bmp 的 data，标记 dirty 使 CGImageRef 失效
            if (ret)
            {
                GdiBitmap *oldSurf = (GdiBitmap *)GetGdiObjPtr(ret);
                if (oldSurf)
                    oldSurf->markDirty();
            }
        }
        if (GetGdiObjPtr(h))
        {
            BITMAP bm;
            GetObject(h,sizeof(bm),&bm);
            GdiBitmap *surf = (GdiBitmap *)GetGdiObjPtr(h);
            int width = surf->width;
            int height = surf->height;
            int stride = surf->stride;
            unsigned char *data = surf->data;
            CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
            
            if (colorSpace && data && width >= 0 && height >= 0 &&
                (bm.bmBitsPixel==32 || bm.bmBitsPixel==24))
            {
                // 24bpp 位图内部同样按 4B/px BGRX 存储（见 GdiBitmapCreate），
                // 唯一区别是 skip 字节无意义——必须用 AlphaNoneSkipFirst：
                // 若按 premultiplied 解读，calloc 出的 skip 字节=0 会把整图当全透明
                CGBitmapInfo bmi = (bm.bmBitsPixel == 24)
                    ? (kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little)
                    : (kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
                if(width==0 || height==0){
                    static char emptyCanvas[4];
                    hdc->cgCtx = CGBitmapContextCreate(emptyCanvas, 1, 1, 8, 4, colorSpace, bmi);
                }else{
                    hdc->cgCtx = CGBitmapContextCreate(data, width, height, 8, stride, colorSpace, bmi);
                }
                CGColorSpaceRelease(colorSpace);
                if (hdc->cgCtx)
                {
                    hdc->cgCtxOwned = TRUE;
                    *hdc->worldMtx = CGAffineTransformIdentity;
                    hdc->ptOrigin.x = hdc->ptOrigin.y = 0;
                    // 新 CG context 的 CGContextSaveGState 栈是空的，必须同步清理 HDC 的
                    // stateStack 和 nSave，否则旧 context 上遗留的 SaveDC 状态会导致
                    // RestoreDC 在新 context 上 CGContextRestoreGState 无效（无对应 save），
                    // CTM 和 clip 无法正确恢复。
                    hdc->stateStack.clear();
                    hdc->nSave = 0;
                    CGContextTranslateCTM(hdc->cgCtx, 0, height);
                    CGContextScaleCTM(hdc->cgCtx, 1.0, -1.0);
                }
                hdc->bmp = (HBITMAP)h;
            }
        }
        break;
    }
    }
    return ret;
}

BOOL DeleteObject(HGDIOBJ hObj)
{
    return CloseHandle(ToGdiHandle(hObj));
}

int SaveDC(HDC hdc)
{
    return hdc->SaveState();
}

BOOL RestoreDC(HDC hdc, int nSavedDC)
{
    return hdc->RestoreState(nSavedDC);
}

// CGContextGetClipBoundingBox reports the clip bounding box in USER
// coordinates; report it unchanged so the region stays in the current
// logical space (see the clip semantics note above calc_total).
// Note: CG cannot enumerate the exact clip, so a non-rectangular clip is
// approximated by its bounding box.
static inline bool clip_box_unbounded(const CGRect &bb)
{ // an unset (infinite) clip reports a null or astronomically large box
    return CGRectIsNull(bb) || bb.origin.x <= -1e18 || bb.origin.y <= -1e18 || bb.size.width >= 1e18 || bb.size.height >= 1e18;
}

int GetClipRgn(HDC hdc, HRGN hrgn)
{
    if (!hdc->cgCtx)
        return 0;
    /* 从精确记账导出完整 region(当前逻辑坐标)，与 CG 的精确裁剪同一口径。
     * 只报 bbox 会让 SOUI 把 CG 空洞里的行误判为可见 -> 整行文字消失。 */
    if (hdc->hClipRgn)
    {
        CombineRgn(hrgn, hdc->hClipRgn, NULL, RGN_COPY);
        return GetRgnBox(hrgn, NULL) == NULLREGION ? 0 : 1;
    }
    // 未设裁剪：按 Win32 返回"无裁剪区"。
    return 0;
}

int SelectClipRgn(HDC hdc, HRGN hrgn)
{
    if (!hdc->cgCtx)
        return 0;
    // apply with the active CTM so the region is interpreted in the current
    // logical space (see the clip semantics note above calc_total)
    ApplyRegion(hdc->cgCtx, hrgn);
    // 同步精确记账：替换语义，存当前逻辑坐标原样；NULL=移除裁剪。
    if (hdc->hClipRgn)
    {
        DeleteObject(hdc->hClipRgn);
        hdc->hClipRgn = NULL;
    }
    if (hrgn)
        hdc->hClipRgn = appleClipCopy(hrgn);
    /* hrgn == NULL 是 Win32 规定的「移除裁剪区」入参（ApplyRegion 已经支持），
     * 不能拿它去问包围盒类型：GetRgnBox → GDI_GetObjPtr 会直接解引用空句柄。
     * 移除后裁剪区就是整个绘制面，按 SIMPLEREGION 回报，与其余后端口径一致。 */
    return hrgn ? GetRgnBox(hrgn, NULL) : SIMPLEREGION;
}

// 当前绘制面的完整区域（逻辑坐标）。RGN_AND/RGN_DIFF 在无记账时需要它作为
// "当前 clip = 全集"的初值，与 cairo 后端 GetClipRgn 未设裁剪时返回 0 后由
// 调用方把 input 当作全集处理保持一致。
static HRGN appleSurfaceRgn(HDC hdc)
{
    GdiBitmap *bmp = (GdiBitmap *)GetGdiObjPtr(hdc->bmp);
    int w = bmp ? bmp->width : 0;
    int h = bmp ? bmp->height : 0;
    return CreateRectRgn(0, 0, w, h);
}

// Win32 clip APIs report how complex the resulting clip is (NULLREGION /
// SIMPLEREGION / COMPLEXREGION) and use ERROR (0) only on failure. Clients
// such as cairo treat a 0 return as failure, so a successful clip update must
// report a region type. CG cannot enumerate the resulting clip, so the type is
// derived from the region that was applied.
static int RegionType(HRGN hRgn)
{
    DWORD dwCount = GetRegionData(hRgn, 0, nullptr);
    if (dwCount == 0)
        return NULLREGION;
    RGNDATA *pData = (RGNDATA *)malloc(dwCount);
    if (!pData)
        return COMPLEXREGION;
    GetRegionData(hRgn, dwCount, pData);
    int type = pData->rdh.nCount == 0 ? NULLREGION
             : (pData->rdh.nCount == 1 ? SIMPLEREGION : COMPLEXREGION);
    free(pData);
    return type;
}

int ExtSelectClipRgn(HDC hdc, HRGN hrgn, int mode)
{
    if (!hdc->cgCtx)
        return 0;
    /* 所有模式走同一条路径：读当前记账(无记账=全集) → 布尔算完整结果 →
     * 一次性 ApplyRegion(精确) → 记账=同一份结果。CG 真裁剪与 GetClipRgn
     * 由同一份 region 决定，从根上杜绝两侧分叉。 */
    HRGN rgnNow = CreateRectRgn(0, 0, 0, 0);
    if (hdc->hClipRgn)
        CombineRgn(rgnNow, hdc->hClipRgn, NULL, RGN_COPY);
    else if (mode != RGN_COPY)       // 未设裁剪 = 全集，供 AND/DIFF/OR/XOR 求交
    {
        HRGN rgnFull = appleSurfaceRgn(hdc);
        CombineRgn(rgnNow, rgnFull, NULL, RGN_COPY);
        DeleteObject(rgnFull);
    }

    int ret;
    if (mode == RGN_COPY)
    {
        if (hrgn)
            CombineRgn(rgnNow, hrgn, NULL, RGN_COPY);
        else
        {
            HRGN rgnFull = appleSurfaceRgn(hdc);
            CombineRgn(rgnNow, rgnFull, NULL, RGN_COPY); // NULL+COPY = 移除裁剪(全集)
            DeleteObject(rgnFull);
        }
        ret = hrgn ? RegionType(hrgn) : SIMPLEREGION;
    }
    else
    {
        ret = CombineRgn(rgnNow, rgnNow, hrgn, mode);
    }

    ApplyRegion(hdc->cgCtx, rgnNow);
    if (hdc->hClipRgn) { DeleteObject(hdc->hClipRgn); hdc->hClipRgn = NULL; }
    hdc->hClipRgn = appleClipCopy(rgnNow);
    DeleteObject(rgnNow);
    return ret;
}

int ExcludeClipRect(HDC hdc, int left, int top, int right, int bottom)
{
    // the rect is in logical coordinates; the clip API applies it under the
    // active CTM, matching Win32 where Intersect/ExcludeClipRect take
    // logical units
    HRGN hrgn = CreateRectRgn(left, top, right, bottom);
    int ret = ExtSelectClipRgn(hdc, hrgn, RGN_DIFF);
    DeleteObject(hrgn);
    return ret;
}

int IntersectClipRect(HDC hdc, int left, int top, int right, int bottom)
{
    HRGN hrgn = CreateRectRgn(left, top, right, bottom);
    int ret = ExtSelectClipRgn(hdc, hrgn, RGN_AND);
    DeleteObject(hrgn);
    return ret;
}

HGDIOBJ GetCurrentObject(HDC hdc, UINT type)
{
    switch (type)
    {
    case OBJ_PEN:
        return hdc->pen;
    case OBJ_BRUSH:
        return hdc->brush;
    case OBJ_BITMAP:
        return hdc->bmp;
    case OBJ_FONT:
        return hdc->hfont;
    }
    return HGDIOBJ(0);
}

int GetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT cLines, LPVOID lpvBits, LPBITMAPINFO lpbmi, UINT usage)
{
    if (!hbm || !lpbmi)
        return 0;
    BITMAP bm = { 0 };
    if (!GetObject(hbm, sizeof(bm), &bm))
        return 0;
    GdiBitmap *gb = (GdiBitmap *)GetGdiObjPtr(hbm);
    if (!gb || !gb->data)
        return 0;
    // only 4-byte-per-pixel formats are supported for conversion
    if (gb->format != GDI_BMP_ARGB32 && gb->format != GDI_BMP_RGB24)
        return 0;
    const unsigned char *data = gb->data;
    int wid = bm.bmWidth;
    int hei = bm.bmHeight;
    int srcStride = gb->stride;

    if (!lpvBits)
    {
        // query mode: fill the header describing the bitmap
        BITMAPINFOHEADER &h = lpbmi->bmiHeader;
        h.biSize = sizeof(BITMAPINFOHEADER);
        h.biWidth = wid;
        h.biHeight = hei; // positive => bottom-up, like a Win32 DDB
        h.biPlanes = 1;
        h.biBitCount = bm.bmBitsPixel;
        h.biCompression = BI_RGB;
        h.biSizeImage = ((wid * h.biBitCount / 8) + 3) / 4 * 4 * hei;
        h.biXPelsPerMeter = 0;
        h.biYPelsPerMeter = 0;
        h.biClrUsed = 0;
        h.biClrImportant = 0;
        return 1;
    }

    // copy mode: convert into the caller-requested format
    int outBpp = lpbmi->bmiHeader.biBitCount;
    if (outBpp != 24 && outBpp != 32)
        return 0;
    bool topDown = lpbmi->bmiHeader.biHeight < 0;
    if (start >= (UINT)hei)
        return 0;
    UINT lines = (cLines < (UINT)(hei - start)) ? cLines : (UINT)(hei - start);
    int outStride = ((wid * outBpp / 8) + 3) / 4 * 4;
    unsigned char *dstBase = (unsigned char *)lpvBits;
    for (UINT j = 0; j < lines; j++)
    {
        // scan lines are counted from the bottom of a bottom-up DIB
        int srcRow = topDown ? (int)(start + j) : (hei - 1 - (int)(start + j));
        const unsigned char *src = data + (size_t)srcRow * srcStride;
        unsigned char *dst = dstBase + (size_t)j * outStride;
        // internal storage of both GDI_BMP_ARGB32 and GDI_BMP_RGB24 is
        // 4-byte premultiplied BGRA
        if (outBpp == 32)
        {
            memcpy(dst, src, (size_t)wid * 4);
        }
        else
        {
            for (int x = 0; x < wid; x++)
            {
                dst[x * 3 + 0] = src[x * 4 + 0];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4 + 2];
            }
        }
    }
    return (int)lines;
}

// 检查矩阵是否是单位矩阵
static int matrix_is_identity(const CGAffineTransform *matrix)
{
    return CGAffineTransformIsIdentity(*matrix);
}

static bool matrix_inverse(double A[3][3], double A_inv[3][3])
{
    double det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) + A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);

    if (det == 0)
    {
        return false;
    }

    A_inv[0][0] = (A[1][1] * A[2][2] - A[1][2] * A[2][1]) / det;
    A_inv[0][1] = (A[0][2] * A[2][1] - A[0][1] * A[2][2]) / det;
    A_inv[0][2] = (A[0][1] * A[1][2] - A[0][2] * A[1][1]) / det;
    A_inv[1][0] = (A[1][2] * A[2][0] - A[1][0] * A[2][2]) / det;
    A_inv[1][1] = (A[0][0] * A[2][2] - A[0][2] * A[2][0]) / det;
    A_inv[1][2] = (A[0][2] * A[1][0] - A[0][0] * A[1][2]) / det;
    A_inv[2][0] = (A[1][0] * A[2][1] - A[1][1] * A[2][0]) / det;
    A_inv[2][1] = (A[0][1] * A[2][0] - A[0][0] * A[2][1]) / det;
    A_inv[2][2] = (A[0][0] * A[1][1] - A[0][1] * A[1][0]) / det;
    return true;
}

static bool cg_matrix_inverse(const CGAffineTransform *src, CGAffineTransform *inv)
{
    if (!CGAffineTransformIsInvertible(*src))
        return false;
    *inv = CGAffineTransformInvert(*src);
    return true;
}

BOOL InvertRgn(HDC hdc, HRGN hrgn)
{
    if (!hrgn)
        return FALSE;
    if (!hdc->cgCtx)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    ApplyRegion(ctx, hrgn);
    RECT rc;
    GetRgnBox(hrgn, &rc);
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
    CGContextSetBlendMode(ctx, kCGBlendModeXOR);
    CGContextFillRect(ctx, CGRectMake(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top));
    CGContextRestoreGState(ctx);
    return TRUE;
}

int GetClipBox(HDC hdc, LPRECT lprect)
{
    if (!hdc->cgCtx)
    {
        SetRectEmpty(lprect);
        return NULLREGION;
    }
    // CGContextGetClipBoundingBox reports extents in USER (logical)
    // coordinates; Win32 GetClipBox also returns logical coordinates, so no
    // transform is needed (see the clip semantics note above calc_total).
    CGRect bb = CGContextGetClipBoundingBox(hdc->cgCtx);
    if (clip_box_unbounded(bb))
    { // no clip set: the effective Win32 clip is the whole bitmap surface
        GdiBitmap *bmp = (GdiBitmap *)GetGdiObjPtr(hdc->bmp);
        if (bmp)
        {
            lprect->left = 0;
            lprect->top = 0;
            lprect->right = bmp->width;
            lprect->bottom = bmp->height;
            return COMPLEXREGION;
        }
        SetRectEmpty(lprect);
        return NULLREGION;
    }
    lprect->left = (LONG)floor(bb.origin.x + 0.5);
    lprect->top = (LONG)floor(bb.origin.y + 0.5);
    lprect->right = (LONG)floor(bb.origin.x + bb.size.width + 0.5);
    lprect->bottom = (LONG)floor(bb.origin.y + bb.size.height + 0.5);
    if (IsRectEmpty(lprect))
        return NULLREGION;
    return COMPLEXREGION;
}

BOOL FillRgn(HDC hdc, HRGN hrgn, HBRUSH hbr)
{
    if (!hrgn || GetObjectType(hrgn) != OBJ_REGION)
        return FALSE;
    BOOL ret = FALSE;
    if (!hdc->cgCtx)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    ApplyRegion(ctx, hrgn);
    RECT rc;
    GetRgnBox(hrgn, &rc);
    double wid = rc.right - rc.left, hei = rc.bottom - rc.top;
    if (ApplyBrush(hdc, hbr, wid, hei, rc.left, rc.top))
    {
        ApplyRop2(ctx, hdc->rop2);
        CGContextFillRect(ctx, CGRectMake(0, 0, wid, hei));
        ret = TRUE;
    }
    CGContextRestoreGState(ctx);
    return ret;
}

BOOL FrameRgn(HDC hdc, HRGN hrgn, HBRUSH hbr, int nWidth, int nHeight)
{
    if (!hrgn || GetObjectType(hrgn) != OBJ_REGION)
        return FALSE;
    if (!hdc->cgCtx)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    ApplyRegion(ctx, hrgn);
    RECT rc;
    GetRgnBox(hrgn, &rc);
    double rgn_wid = rc.right - rc.left, rgn_hei = rc.bottom - rc.top;
    ApplyPen(hdc, (HPEN)hdc->pen, rgn_wid, rgn_hei, rc.left, rc.top);
    ApplyRop2(ctx, hdc->rop2);
    CGContextStrokePath(ctx);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL WINAPI DrawFocusRect(HDC hdc,       // handle to device context
                          CONST RECT *rc // logical coordinates
)
{
    HBRUSH hOldBrush;
    HPEN hOldPen, hNewPen;
    INT oldDrawMode, oldBkMode;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGContextSetShouldAntialias(ctx, false);
    hOldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    hNewPen = CreatePen(PS_DOT, 1, 0);
    hOldPen = (HPEN)SelectObject(hdc, hNewPen);
    oldDrawMode = SetROP2(hdc, R2_NOT);
    Rectangle(hdc, rc->left, rc->top, rc->right, rc->bottom);
    SetROP2(hdc, oldDrawMode);
    SelectObject(hdc, hOldPen);
    DeleteObject(hNewPen);
    SelectObject(hdc, hOldBrush);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL PaintRgn(HDC hdc, HRGN hrgn)
{
    return FillRgn(hdc, hrgn, (HBRUSH)hdc->brush);
}


static void drawImage(CGContextRef context, CGRect targetRect, CGImageRef cgImage, CGRect srcRect, BOOL bXFlip=FALSE, BOOL bYFlip=FALSE)
{
    //as scanlines of cgImage are bottomup arranged, yflip should true as default. 
    CGFloat imageWidth = CGImageGetWidth(cgImage);
    CGFloat imageHeight = CGImageGetHeight(cgImage);
    
    // 计算缩放：目标大小 / 源大小
    float scaleX = targetRect.size.width / srcRect.size.width;
    float scaleY = targetRect.size.height / srcRect.size.height;
    // 验证源矩形
    CGRect validSrc = CGRectIntersection(srcRect, CGRectMake(0, 0, imageWidth, imageHeight));
    if (CGRectIsEmpty(validSrc)) return;
    //calc draw the whole image would occupied target rect.
    //step 1, offset target origin.
    float x_ori = targetRect.origin.x - srcRect.origin.x * scaleX;
    float y_ori = targetRect.origin.y - srcRect.origin.y * scaleY;
    //step 2, calc target size.
    float cx_target = targetRect.size.width * imageWidth / validSrc.size.width;
    float cy_target = targetRect.size.height * imageHeight / validSrc.size.height;

    float tx = x_ori + (bXFlip?cx_target:0);
    float ty = y_ori + (bYFlip?0:cy_target);

    CGContextTranslateCTM(context, tx,ty);
    CGContextScaleCTM(context, bXFlip?-1.0f:1.0f, bYFlip?1.0f:-1.0f);
    CGContextDrawImage(context, 
                      CGRectMake(0, 0, cx_target, cy_target), 
                      cgImage);    
}

BOOL AlphaBlend(HDC hdc, int x, int y, int wDst, int hDst, HDC hdcSrc, int x1, int y1, int wSrc, int hSrc, BLENDFUNCTION ftn)
{
    assert(hdc && hdcSrc);
    if(!hdc->cgCtx || !hdcSrc->cgCtx) return 0;
    CGContextRef ctx = hdc->cgCtx;
    CGImageRef srcImg = CreateCGImageFromBitmap(hdcSrc->bmp);
    if(!srcImg) return 0;
    CGContextSaveGState(ctx);
    // Convert x1/y1 from source-DC logical coords to image coords
    // (logical + worldMtx translation + viewport origin).
    x1 += hdcSrc->worldMtx->tx + hdcSrc->ptOrigin.x;
    y1 += hdcSrc->worldMtx->ty + hdcSrc->ptOrigin.y;
    CGRect clipRect = CGRectMake(x, y, wDst, hDst);
    CGContextClipToRect(ctx, clipRect);
    CGRect dstRect = CGRectMake(x, y, wDst, hDst);
    CGRect srcRect = CGRectMake(x1, y1, wSrc, hSrc);
    if (ftn.SourceConstantAlpha != 255)
        CGContextSetAlpha(ctx, ftn.SourceConstantAlpha * 1.0 / 255.0);
    ApplyRop2(ctx, hdc->rop2);
    drawImage(ctx, dstRect, srcImg,srcRect);
    CGContextRestoreGState(ctx);
    CGImageRelease(srcImg);
    return TRUE;
}

static BOOL AlphaBlendEx(HDC hdc, int x, int y, int wDst, int hDst, CGImageRef src, int x1, int y1, int wSrc, int hSrc, BLENDFUNCTION ftn, int filterLevel)
{
    assert(hdc);
    if(!hdc->cgCtx) return 0;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGRect dstRect = CGRectMake(x, y, wDst, hDst);
    CGRect srcRect = CGRectMake(x1,y1, wSrc,hSrc);
    CGContextClipToRect(ctx, dstRect);
    if (ftn.SourceConstantAlpha != 255)
        CGContextSetAlpha(ctx, ftn.SourceConstantAlpha * 1.0 / 255.0);
    CGInterpolationQuality quality;
    switch (filterLevel)
    {
    case FILTER_FAST:
        quality = kCGInterpolationNone;
        break;
    case FILTER_MIDIUM:
        quality = kCGInterpolationMedium;
        break;
    case FILTER_BEST:
        quality = kCGInterpolationHigh;
        break;
    default:
        quality = kCGInterpolationDefault;
        break;
    }
    CGContextSetInterpolationQuality(ctx, quality);
    ApplyRop2(ctx, hdc->rop2);
    drawImage(ctx, dstRect, src, srcRect);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL DrawBitmapEx(HDC hdc, LPCRECT pRcDest, HBITMAP bmp, LPCRECT pRcSrc, UINT expendMode, BYTE byAlpha /*=0xFF*/)
{
    if (!bmp)
        return FALSE;
    CGImageRef src = CreateCGImageFromBitmap(bmp);
    if(!src) return FALSE;
    int filterLevel = HIWORD(expendMode);
    expendMode = LOWORD(expendMode);

    BLENDFUNCTION bf = { AC_SRC_OVER, 0, byAlpha, AC_SRC_ALPHA };
    if (expendMode == EXPEND_MODE_NONE)
    {
        ::AlphaBlendEx(hdc, pRcDest->left, pRcDest->top, pRcSrc->right - pRcSrc->left, pRcSrc->bottom - pRcSrc->top, src, pRcSrc->left, pRcSrc->top, pRcSrc->right - pRcSrc->left, pRcSrc->bottom - pRcSrc->top, bf, filterLevel);
    }
    else if (expendMode == EXPEND_MODE_STRETCH)
    {
        ::AlphaBlendEx(hdc, pRcDest->left, pRcDest->top, pRcDest->right - pRcDest->left, pRcDest->bottom - pRcDest->top, src, pRcSrc->left, pRcSrc->top, pRcSrc->right - pRcSrc->left, pRcSrc->bottom - pRcSrc->top, bf, filterLevel);
    }
    else // if(expendMode == EXPEND_MODE_TILE)
    {
        ::SaveDC(hdc);
        ::IntersectClipRect(hdc, pRcDest->left, pRcDest->top, pRcDest->right, pRcDest->bottom);
        int nWid = pRcSrc->right - pRcSrc->left;
        int nHei = pRcSrc->bottom - pRcSrc->top;
        for (int y = pRcDest->top; y < pRcDest->bottom; y += nHei)
        {
            for (int x = pRcDest->left; x < pRcDest->right; x += nWid)
            {
                ::AlphaBlendEx(hdc, x, y, nWid, nHei, src, pRcSrc->left, pRcSrc->top, nWid, nHei, bf, filterLevel);
            }
        }
        ::RestoreDC(hdc, -1);
    }
    CGImageRelease(src);
    return TRUE;
}

static BOOL IsRectNormal(const RECT *prc)
{
    return prc->left < prc->right && prc->top < prc->bottom;
}

BOOL DrawBitmap9Patch(HDC hdc, LPCRECT pRcDest, HBITMAP hBmp, LPCRECT pRcSrc, LPCRECT pRcSourMargin, UINT expendMode, BYTE byAlpha /*=0xFF*/)
{
    LONG xDest[4] = { pRcDest->left, pRcDest->left + pRcSourMargin->left, pRcDest->right - pRcSourMargin->right, pRcDest->right };
    LONG xSrc[4] = { pRcSrc->left, pRcSrc->left + pRcSourMargin->left, pRcSrc->right - pRcSourMargin->right, pRcSrc->right };
    LONG yDest[4] = { pRcDest->top, pRcDest->top + pRcSourMargin->top, pRcDest->bottom - pRcSourMargin->bottom, pRcDest->bottom };
    LONG ySrc[4] = { pRcSrc->top, pRcSrc->top + pRcSourMargin->top, pRcSrc->bottom - pRcSourMargin->bottom, pRcSrc->bottom };

    //首先保证九宫分割正常
    if (!(xSrc[0] <= xSrc[1] && xSrc[1] <= xSrc[2] && xSrc[2] <= xSrc[3]))
        return FALSE;
    if (!(ySrc[0] <= ySrc[1] && ySrc[1] <= ySrc[2] && ySrc[2] <= ySrc[3]))
        return FALSE;

    //调整目标位置
    int nDestWid = pRcDest->right - pRcDest->left;
    int nDestHei = pRcDest->bottom - pRcDest->top;

    if ((pRcSourMargin->left + pRcSourMargin->right) > nDestWid)
    { //边缘宽度大于目标宽度的处理
        if (pRcSourMargin->left >= nDestWid)
        { //只绘制左边部分
            xSrc[1] = xSrc[2] = xSrc[3] = xSrc[0] + nDestWid;
            xDest[1] = xDest[2] = xDest[3] = xDest[0] + nDestWid;
        }
        else if (pRcSourMargin->right >= nDestWid)
        { //只绘制右边部分
            xSrc[0] = xSrc[1] = xSrc[2] = xSrc[3] - nDestWid;
            xDest[0] = xDest[1] = xDest[2] = xDest[3] - nDestWid;
        }
        else
        { //先绘制左边部分，剩余的用右边填充
            int nRemain = xDest[3] - xDest[1];
            xSrc[2] = xSrc[3] - nRemain;
            xDest[2] = xDest[3] - nRemain;
        }
    }

    if (pRcSourMargin->top + pRcSourMargin->bottom > nDestHei)
    {
        if (pRcSourMargin->top >= nDestHei)
        { //只绘制上边部分
            ySrc[1] = ySrc[2] = ySrc[3] = ySrc[0] + nDestHei;
            yDest[1] = yDest[2] = yDest[3] = yDest[0] + nDestHei;
        }
        else if (pRcSourMargin->bottom >= nDestHei)
        { //只绘制下边部分
            ySrc[0] = ySrc[1] = ySrc[2] = ySrc[3] - nDestHei;
            yDest[0] = yDest[1] = yDest[2] = yDest[3] - nDestHei;
        }
        else
        { //先绘制左边部分，剩余的用右边填充
            int nRemain = yDest[3] - yDest[1];
            ySrc[2] = ySrc[3] - nRemain;
            yDest[2] = yDest[3] - nRemain;
        }
    }

    //定义绘制模式
    UINT mode[3][3] = { { EXPEND_MODE_NONE, expendMode, EXPEND_MODE_NONE }, { expendMode, expendMode, expendMode }, { EXPEND_MODE_NONE, expendMode, EXPEND_MODE_NONE } };
    Antialias oldAntialias = GetAntialiasMode(hdc);
    SetAntialiasMode(hdc, ANTIALIAS_NONE); //关闭抗锯齿，否则图片拼接边缘可能出现缝隙。
    for (int y = 0; y < 3; y++)
    {
        if (ySrc[y] == ySrc[y + 1])
            continue;
        for (int x = 0; x < 3; x++)
        {
            if (xSrc[x] == xSrc[x + 1])
                continue;
            RECT rcSrc = { xSrc[x], ySrc[y], xSrc[x + 1], ySrc[y + 1] };
            RECT rcDest = { xDest[x], yDest[y], xDest[x + 1], yDest[y + 1] };

            if (!IsRectNormal(&rcSrc) || !IsRectNormal(&rcDest))
                continue;
            DrawBitmapEx(hdc, &rcDest, hBmp, &rcSrc, mode[y][x], byAlpha);
        }
    }
    SetAntialiasMode(hdc, oldAntialias);

    return TRUE;
}

/* GDI 逐位光栅操作（SRCAND=dest&src / SRCPAINT=dest|src / SRCINVERT=dest^src）。
 * CG 的 blend 模式只做 alpha 混合——DestinationIn/Normal/XOR 在不透明源下分别
 * 退化为"无操作/SRCCOPY/|d-s|"，与 Windows 的按位语义不符（drawgroup11 实测），
 * 必须逐像素运算。
 * 存储布局：GdiBitmap 的 ARGB32/RGB24 均为 4B/px BGRX（little-endian
 * premultiplied BGRA；RGB24 的 X 字节无意义，见 GdiBitmapCreate 的 stride=width*4
 * 与 UpdateDIBPixmap 的 3→4B 转换），bpp 恒为 4。逐位运算只作用于 B/G/R 三个
 * 字节；第 4 字节保留目标原值——不透明像素上 premultiplied==straight，逐位结果
 * 与真 GDI 一致，且避免 SRCINVERT 把 alpha 异或成 0 在 ARGB32 目标上凿出透明洞。
 * src 坐标已由调用方折算为源位图像素坐标；目标矩形经 calc_total（worldMtx+
 * ptOrigin，与 cgCtx CTM 经 update_transform 保持同步）折算为像素坐标，取轴对齐
 * 包围盒（平移/缩放精确，旋转场景 GDI BitBlt 本身亦未定义）。
 * 源越界像素跳过（保留目标，GDI 裁剪语义）。写后 markDirty 使 CGImage 缓存失效。
 * srcSpanX/srcSpanY 为源矩形跨度（BitBlt 传 cx/cy，StretchBlt 传 cx1/cy1）。 */
static BOOL BitBltRasterOp(HDC hdcDst, int x, int y, int cx, int cy,
                           GdiBitmap *src, int sx, int sy,
                           int srcSpanX, int srcSpanY, DWORD rop)
{
    if (cx <= 0 || cy <= 0 || srcSpanX <= 0 || srcSpanY <= 0)
        return FALSE;
    if (!hdcDst || !hdcDst->worldMtx || !src || !src->data)
        return FALSE;
    GdiBitmap *dst = (GdiBitmap *)GetGdiObjPtr(hdcDst->bmp);
    if (!dst || !dst->data)
        return FALSE;
    /* 窗口 DC 在 WM_PAINT 期间 cgCtx 是窗口系统传入的 NSView 上下文
     * (cgCtxOwned=FALSE)，hdc->bmp 只是占位位图、并非显示目标——此时
     * 逐像素直写是不可见的，必须返回 FALSE 让调用方走 CG 混合模式回退。
     * cgCtxOwned=TRUE 时 cgCtx 必是 SelectObject 创建的、覆盖 bmp data
     * 的 CGBitmapContext，直写有效（内存 DC 即此情形）。 */
    if (!hdcDst->cgCtxOwned)
        return FALSE;
    if ((dst->format != GDI_BMP_ARGB32 && dst->format != GDI_BMP_RGB24) ||
        (src->format != GDI_BMP_ARGB32 && src->format != GDI_BMP_RGB24))
        return FALSE;

    /* 目标 DC 用户矩形 -> 像素矩形：两角经当前变换，取轴对齐包围盒 */
    CGAffineTransform totalDst = *hdcDst->worldMtx;
    totalDst.tx += hdcDst->ptOrigin.x;
    totalDst.ty += hdcDst->ptOrigin.y;
    CGPoint p0 = CGPointApplyAffineTransform(CGPointMake((CGFloat)x, (CGFloat)y), totalDst);
    CGPoint p1 = CGPointApplyAffineTransform(CGPointMake((CGFloat)(x + cx), (CGFloat)(y + cy)), totalDst);
    int px = (int)floor(p0.x < p1.x ? p0.x : p1.x);
    int py = (int)floor(p0.y < p1.y ? p0.y : p1.y);
    int pw = (int)ceil(p0.x < p1.x ? p1.x : p0.x) - px;
    int ph = (int)ceil(p0.y < p1.y ? p1.y : p0.y) - py;
    if (pw <= 0 || ph <= 0)
        return TRUE; /* 目标矩形为空：无事可做 */

    const unsigned char *sdata = src->data;
    int sstride = src->stride, sw = src->width, sh = src->height;
    /* 快照是紧凑缓冲（行宽 cw*4），有效区域 [snapX0, snapX0+svw) x
     * [snapY0, snapY0+svh)，采样时按 snap 原点换算 */
    std::vector<unsigned char> snap;
    int snapX0 = 0, snapY0 = 0; /* 源视图 (0,0) 对应的全局像素坐标 */
    int svw = sw, svh = sh;     /* 源视图有效宽高 */
    if (dst == src)
    {
        /* self-blit：先把源矩形快照出来，避免同位图读写重叠互相破坏
         * （真实 GDI 对重叠 blit 亦按"先读后写"处理） */
        int cx0 = sx < 0 ? 0 : sx;
        int cy0 = sy < 0 ? 0 : sy;
        int cx1 = sx + srcSpanX > sw ? sw : sx + srcSpanX;
        int cy1 = sy + srcSpanY > sh ? sh : sy + srcSpanY;
        int cw = cx1 > cx0 ? cx1 - cx0 : 0;
        int ch = cy1 > cy0 ? cy1 - cy0 : 0;
        if (cw > 0 && ch > 0)
        {
            snap.resize((size_t)cw * ch * 4);
            for (int r = 0; r < ch; r++)
                memcpy(&snap[(size_t)r * cw * 4],
                       src->data + (size_t)(cy0 + r) * sstride + (size_t)cx0 * 4,
                       (size_t)cw * 4);
            sdata = &snap[0];
            sstride = cw * 4;
            snapX0 = cx0;
            snapY0 = cy0;
            svw = cw;
            svh = ch;
        }
        else
            sdata = nullptr; /* 源矩形完全越界 */
    }

    for (int j = 0; j < ph; j++)
    {
        int dy = py + j;
        if (dy < 0 || dy >= dst->height)
            continue;
        unsigned char *drow = dst->data + (size_t)dy * dst->stride;
        int syj = sy + (int)((double)j * srcSpanY / ph);
        const unsigned char *srow = (sdata && syj >= snapY0 && syj - snapY0 < svh)
                                        ? sdata + (size_t)(syj - snapY0) * sstride
                                        : nullptr;
        for (int i = 0; i < pw; i++)
        {
            int dx = px + i;
            if (dx < 0 || dx >= dst->width || !srow)
                continue;
            int sxi = sx + (int)((double)i * srcSpanX / pw);
            if (sxi < snapX0 || sxi - snapX0 >= svw)
                continue; /* 源位图之外：保留目标 */
            unsigned char *d = drow + (size_t)dx * 4;
            const unsigned char *s = srow + (size_t)(sxi - snapX0) * 4;
            switch (rop)
            {
            case SRCAND:
                d[0] &= s[0]; d[1] &= s[1]; d[2] &= s[2];
                break;
            case SRCPAINT:
                d[0] |= s[0]; d[1] |= s[1]; d[2] |= s[2];
                break;
            case SRCINVERT:
                d[0] ^= s[0]; d[1] ^= s[1]; d[2] ^= s[2];
                break;
            }
        }
    }
    dst->markDirty();
    return TRUE;
}

BOOL BitBlt(HDC hdc, int x, int y, int cx, int cy, HDC hdcSrc, int x1, int y1, DWORD rop)
{
    assert(hdc && hdcSrc);
    if(!hdc->cgCtx || !hdcSrc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGImageRef src = CreateCGImageFromBitmap(hdcSrc->bmp);
    if(!src) return FALSE;
    if (hdc == hdcSrc)
    {
        // self-blit: the CGImage aliases the source bitmap's live memory,
        // which is also the draw destination — snapshot it first (same guard
        // as the cairo backend's surface copy)
        CGImageRef snap = CGImageCreateCopy(src);
        CGImageRelease(src);
        src = snap;
        if (!src) return FALSE;
    }

    // Convert x1/y1 from source-DC user (logical) coordinates to image
    // coordinates.  totalSrc maps logical → image (logical + ptOrigin + worldMtx),
    // so apply it directly (not its inverse).
    {
        CGAffineTransform totalSrc = *hdcSrc->worldMtx;
        totalSrc.tx += hdcSrc->ptOrigin.x;
        totalSrc.ty += hdcSrc->ptOrigin.y;
        CGPoint pt = CGPointMake((CGFloat)x1, (CGFloat)y1);
        pt = CGPointApplyAffineTransform(pt, totalSrc);
        x1 = (int)round(pt.x);
        y1 = (int)round(pt.y);
    }

    CGContextSaveGState(ctx);
    CGRect srcRect = CGRectMake(x1,y1, cx,cy);
    CGRect dstRect = CGRectMake(x, y, cx, cy);
    CGContextClipToRect(ctx, dstRect);
    /* SRCAND/SRCPAINT/SRCINVERT 是逐位运算，CG blend 模式无法表达——走逐像素
     * 路径；helper 无法处理的目标（无位图/ exotic 格式）回退旧的近似混合。 */
    BOOL rasterDone = FALSE;
    if (rop == SRCAND || rop == SRCPAINT || rop == SRCINVERT)
        rasterDone = BitBltRasterOp(hdc, x, y, cx, cy,
                                    (GdiBitmap *)GetGdiObjPtr(hdcSrc->bmp), x1, y1, cx, cy, rop);
    switch (rop)
    {
    case SRCCOPY:
        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        break;
    case SRCINVERT:
        if (rasterDone)
            break;
        CGContextSetBlendMode(ctx, kCGBlendModeXOR);
        break;
    case SRCPAINT:
        if (rasterDone)
            break;
        /* CG 无法逐位 OR；PlusLighter（分量相加后截断）对单色遮罩源
         * （黑/白）与逐位 OR 结果一致，一般彩色也比 Normal 更接近
         * OR（d|s ≤ min(255, d+s)，Normal 则完全覆盖目标）。 */
        CGContextSetBlendMode(ctx, kCGBlendModePlusLighter);
        break;
    case SRCAND:
        if (rasterDone)
            break;
        /* CG 无法逐位 AND；Multiply 对单色遮罩源（黑/白）与逐位 AND
         * 结果一致（d*1=d，d*0=0），是 AND 的标准近似。
         * 原 DestinationIn 只看源 alpha，对不透明源等于空操作。 */
        CGContextSetBlendMode(ctx, kCGBlendModeMultiply);
        break;
    case DSTINVERT:
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
        CGContextSetBlendMode(ctx, kCGBlendModeXOR);
        CGContextFillRect(ctx, dstRect);
        goto bl_done;
    }
    if (!rasterDone)
        drawImage(ctx, dstRect, src, srcRect);
bl_done:
    CGContextRestoreGState(ctx);
    CGImageRelease(src);
    return TRUE;
}

BOOL StretchBlt(HDC hdc, int x, int y, int cx, int cy, HDC hdcSrc, int x1, int y1, int cx1, int cy1, DWORD rop)
{
    assert(hdc && hdcSrc);
    if(!hdc->cgCtx || !hdcSrc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGImageRef src = CreateCGImageFromBitmap(hdcSrc->bmp);
    if(!src) return FALSE;
    if (hdc == hdcSrc)
    {
        // self-blit: snapshot the source image first (aliases live bitmap
        // memory, same guard as BitBlt / the cairo backend)
        CGImageRef snap = CGImageCreateCopy(src);
        CGImageRelease(src);
        src = snap;
        if (!src) return FALSE;
    }

    // 1. 应用源 DC transform（与 BitBlt 一致，对齐 cairo 的 mtxSrc.x0/y0 应用）
    CGAffineTransform totalSrc = *hdcSrc->worldMtx;
    totalSrc.tx += hdcSrc->ptOrigin.x;
    totalSrc.ty += hdcSrc->ptOrigin.y;
    CGPoint pt = CGPointMake((CGFloat)x1, (CGFloat)y1);
    pt = CGPointApplyAffineTransform(pt, totalSrc);
    x1 = (int)round(pt.x);
    y1 = (int)round(pt.y);

    CGContextSaveGState(ctx);

    // 2. clip 到目标矩形（标准化负 w/h，对齐 cairo_rectangle+cairo_clip 行为）
    CGRect dstRect = CGRectStandardize(CGRectMake(x, y, cx, cy));
    CGContextClipToRect(ctx, dstRect);
    /* SRCAND/SRCPAINT/SRCINVERT 逐位运算走逐像素路径（见 BitBltRasterOp）；
     * 源跨度为负（镜像）时 helper 不支持，回退近似混合路径。 */
    BOOL rasterDone = FALSE;
    if (cx1 > 0 && cy1 > 0 && (rop == SRCAND || rop == SRCPAINT || rop == SRCINVERT))
        rasterDone = BitBltRasterOp(hdc, x, y, cx, cy,
                                    (GdiBitmap *)GetGdiObjPtr(hdcSrc->bmp), x1, y1, cx1, cy1, rop);
    // 5. 设置混合模式（对齐 cairo 的 operator 设置）
    switch (rop)
    {
    case SRCCOPY:
        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        break;
    case SRCINVERT:
        if (rasterDone)
            break;
        CGContextSetBlendMode(ctx, kCGBlendModeXOR);
        break;
    case SRCPAINT:
        if (rasterDone)
            break;
        /* CG 无法逐位 OR；PlusLighter（分量相加后截断）对单色遮罩源
         * （黑/白）与逐位 OR 结果一致，一般彩色也比 Normal 更接近
         * OR（d|s ≤ min(255, d+s)，Normal 则完全覆盖目标）。 */
        CGContextSetBlendMode(ctx, kCGBlendModePlusLighter);
        break;
    case SRCAND:
        if (rasterDone)
            break;
        /* CG 无法逐位 AND；Multiply 对单色遮罩源（黑/白）与逐位 AND
         * 结果一致（d*1=d，d*0=0），是 AND 的标准近似。
         * 原 DestinationIn 只看源 alpha，对不透明源等于空操作。 */
        CGContextSetBlendMode(ctx, kCGBlendModeMultiply);
        break;
    case DSTINVERT:
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
        CGContextSetBlendMode(ctx, kCGBlendModeXOR);
        CGContextFillRect(ctx, dstRect);
        goto sb_done;
    }
    if (!rasterDone)
    {
        CGRect srcRect = CGRectStandardize(CGRectMake(x1, y1, cx1, cy1));
        BOOL bXFlip = (cx < 0) ^ (cx1<0);
        BOOL bYFlip = (cy < 0) ^ (cy1<0);
        drawImage(ctx, dstRect, src, srcRect,bXFlip,bYFlip);
    }

sb_done:
    CGContextRestoreGState(ctx);
    CGImageRelease(src);
    return TRUE;
}

INT StretchDIBits(HDC hdc, INT x_dst, INT y_dst, INT width_dst, INT height_dst, INT x_src, INT y_src, INT width_src, INT height_src, const void *bits, const BITMAPINFO *bmi, UINT coloruse, DWORD rop)
{
    /* Win32 有两层独立的"负号"语义，必须分开处理：
     *   - height_src < 0：源 DIB 是 **top-down**（首行在上），CreateDIBitmap
     *     就不能再按 biHeight>0 做 bottom-up 翻转。头和调色板要一起拷贝修改
     *     —— CreateDIBitmap 从 pbmi 里读调色板，只改头会读到悬空调色板。
     *   - StretchBlt 的负源高度：矩形镜像，属于几何变换，与 DIB 行序无关。
     * 光标/图标加载（cursoricon.cpp）同时用到两者：文件里的行数据是
     * bottom-up 的，以负高度传入；正确结果 = "top-down 免翻转 + 镜像"一次
     * 翻转。两层语义混在一起（此前本函数忽略了 top-down 约定）就会双重翻转，
     * 表现为加载的光标 Y 镜像。 */
    BYTE buf[sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD)];
    const BITMAPINFO *bmi_use = bmi;
    if (height_src < 0 && bmi && bmi->bmiHeader.biSize == sizeof(BITMAPINFOHEADER) &&
        bmi->bmiHeader.biHeight > 0)
    {
        DWORD colors = bmi->bmiHeader.biClrUsed;
        if (colors == 0 && bmi->bmiHeader.biBitCount <= 8)
            colors = 1u << bmi->bmiHeader.biBitCount;
        if (bmi->bmiHeader.biCompression == BI_BITFIELDS && colors < 3)
            colors = 3;
        UINT size = bmi->bmiHeader.biSize + colors * sizeof(RGBQUAD);
        if (size <= sizeof(buf))
        {
            memcpy(buf, bmi, size);
            ((BITMAPINFO *)buf)->bmiHeader.biHeight = -bmi->bmiHeader.biHeight;
            bmi_use = (const BITMAPINFO *)buf;
        }
    }
    HBITMAP bmp = CreateDIBitmap(hdc, &bmi_use->bmiHeader, 1, bits, bmi_use, coloruse);
    if (!bmp)
    {
        return 0;
    }
    HDC memdc = CreateCompatibleDC(hdc);
    SelectObject(memdc, bmp);
    (void)StretchBlt(hdc, x_dst, y_dst, width_dst, height_dst, memdc, x_src, y_src, width_src, height_src, rop);
    DeleteDC(memdc);
    DeleteObject(bmp);
    return height_src;
}

// 把 premultiplied BGRA 缓冲包装成 CGImage（provider NULL release callback，
// buf 生命周期由调用方保证：必须存活到绘制完成之后再释放）
static CGImageRef CreateCGImageFromPremultipliedBGRA(unsigned char *buf, int w, int h)
{
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, buf, (size_t)w * (size_t)h * 4, NULL);
    if (!provider)
        return nullptr;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGImageRef img = CGImageCreate(w, h, 8, 32, w * 4, cs,
                                   kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little,
                                   provider, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(provider); // 图像内部 retain provider；buf 须在绘制后释放
    return img;
}

BOOL TransparentBlt(HDC hdcDest, int xoriginDest, int yoriginDest, int wDest, int hDest, HDC hdcSrc, int xoriginSrc, int yoriginSrc, int wSrc, int hSrc, UINT crTransparent)
{
    // Win32 TransparentBlt：源区中 RGB 等于 crTransparent 的像素不绘制（目标
    // 保留原内容），其余像素拉伸拷贝。CG 的蒙版/blend 模式只消费 alpha、没有
    // 颜色比较算子（GDI 的 SetBkColor 掩码 blit 是把比较藏在驱动 blitter 内部），
    // 键控比较无论如何都要做一次逐像素扫描——所以扫描时直接生成"keyed 像素
    // alpha=0"的 premultiplied BGRA 拷贝，最后用 Normal blend 一次绘制到位：
    //   - keyed 像素（alpha=0）不改动目标；
    //   - 非 keyed 像素 alpha=255 时精确覆盖（RGB24/不透明 32bpp 源与真 GDI
    //     逐位一致；带部分 alpha 的 32bpp 源按 source-over 混合，符合实际用途）。
    if (!hdcDest || !hdcSrc || !hdcDest->cgCtx || !hdcSrc->cgCtx)
        return FALSE;
    if (wSrc <= 0 || hSrc <= 0 || wDest <= 0 || hDest <= 0)
        return FALSE;

    CGContextRef ctx = hdcDest->cgCtx;
    GdiBitmap *surf = (GdiBitmap *)GetGdiObjPtr(hdcSrc->bmp);
    if (!surf || !surf->data)
        return FALSE;
    if (surf->format != GDI_BMP_ARGB32 && surf->format != GDI_BMP_RGB24)
        return FALSE;

    // source origin: source-DC logical coords -> bitmap pixel coords (BitBlt-style)
    CGAffineTransform totalSrc = *hdcSrc->worldMtx;
    totalSrc.tx += hdcSrc->ptOrigin.x;
    totalSrc.ty += hdcSrc->ptOrigin.y;
    CGPoint ptSrc = CGPointApplyAffineTransform(CGPointMake((CGFloat)xoriginSrc, (CGFloat)yoriginSrc), totalSrc);
    int sx = (int)round(ptSrc.x);
    int sy = (int)round(ptSrc.y);

    // 逐像素键控：keyed → 全透明（alpha=0），其余原样保留 premultiplied BGRA
    //（含 32bpp 源的 per-pixel alpha；RGB24 源补 alpha=255）。扫描只读源、
    // 先于任何目标写入，自拷贝（hdcDest==hdcSrc）天然安全。
    int kB = GetBValue(crTransparent), kG = GetGValue(crTransparent), kR = GetRValue(crTransparent);
    unsigned char *buf = (unsigned char *)calloc((size_t)wSrc * (size_t)hSrc, 4);
    if (!buf)
        return FALSE;
    for (int j = 0; j < hSrc; j++)
    {
        int bmpY = sy + j; // 数据行 row0=顶部，与 BitBlt 的 srcRect 映射一致
        const unsigned char *srow = (bmpY >= 0 && bmpY < surf->height) ? surf->data + (size_t)bmpY * surf->stride : nullptr;
        unsigned char *drow = buf + (size_t)j * (size_t)wSrc * 4;
        for (int i = 0; i < wSrc; i++)
        {
            int bmpX = sx + i;
            if (!srow || bmpX < 0 || bmpX >= surf->width)
                continue; // 源位图之外：保持全透明，保留目标
            /* GdiBitmap 的 ARGB32/RGB24 均为 4B/px BGRX（RGB24 的 X 字节无意义，
             * stride 恒为 width*4），不能按 3B/px 索引——否则 RGB24 源从第 2 列
             * 起全部错位 */
            const unsigned char *s = srow + (size_t)bmpX * 4;
            if (s[0] == kB && s[1] == kG && s[2] == kR) // 只比 RGB，忽略 alpha（与真 GDI 一致）
                continue;
            unsigned char *d = drow + (size_t)i * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
            d[3] = (surf->format == GDI_BMP_ARGB32) ? s[3] : 0xFF;
        }
    }
    CGImageRef keyed = CreateCGImageFromPremultipliedBGRA(buf, wSrc, hSrc);
    if (!keyed)
    {
        free(buf);
        return FALSE;
    }

    // 一次 Normal blend 绘制到位（keyed 像素 alpha=0 不改动目标，非 keyed 精确覆盖）。
    // 必须显式 Normal：若外层残留 Copy 类混合模式，alpha=0 的 keyed 像素会把目标擦掉。
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, CGRectMake(xoriginDest, yoriginDest, wDest, hDest));
    CGContextSetBlendMode(ctx, kCGBlendModeNormal);
    drawImage(ctx, CGRectMake(xoriginDest, yoriginDest, wDest, hDest), keyed, CGRectMake(0, 0, wSrc, hSrc));
    CGContextRestoreGState(ctx);

    CGImageRelease(keyed);
    free(buf);
    return TRUE;
}

int SetStretchBltMode(HDC hdc, int mode)
{
    // swinx 的位图拉伸由 CoreGraphics 完成，没有可切换的拉伸算法；
    // 按 Win32 的约定返回「原来的」模式（默认 COLORONCOLOR）。
    (void)hdc;
    (void)mode;
    return COLORONCOLOR;
}

BOOL PatBlt(_In_ HDC hdc, _In_ int x, _In_ int y, _In_ int w, _In_ int h, _In_ DWORD rop)
{
    BOOL ret = FALSE;
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGRect rc = CGRectMake(x, y, w, h);
    switch (rop)
    {
    case PATCOPY:
        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        if (ApplyBrush(hdc, (HBRUSH)hdc->brush, w, h, x, y))
        {
            CGContextFillRect(ctx, rc);
            ret = TRUE;
        }
        break;
    case PATINVERT:
        CGContextSetBlendMode(ctx, kCGBlendModeXOR);
        if (ApplyBrush(hdc, (HBRUSH)hdc->brush, w, h, x, y))
        {
            CGContextFillRect(ctx, rc);
            ret = TRUE;
        }
        break;
    case DSTINVERT:
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
        CGContextSetBlendMode(ctx, kCGBlendModeXOR);
        CGContextFillRect(ctx, rc);
        ret = TRUE;
        break;
    case BLACKNESS:
        CGContextSetRGBFillColor(ctx, 0.0, 0.0, 0.0, 1.0);
        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        CGContextFillRect(ctx, rc);
        ret = TRUE;
        break;
    case WHITENESS:
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        CGContextFillRect(ctx, rc);
        ret = TRUE;
        break;
    }
    CGContextRestoreGState(ctx);
    return ret;
}

static bool IsAlpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool IsNumber(char c)
{
    return c >= '0' && c <= '9';
}

static bool IsHex(char c)
{
    return IsNumber(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool IsDigit(char c)
{
    return IsNumber(c) || c == '.' || c == ',';
}

static LPCSTR SkipWord(LPCSTR p)
{
    if (IsAlpha(*p))
    {
        while (*p)
        {
            p = CharNextA(p);
            if (!IsAlpha(*p))
                break;
        }
    }
    return p;
}

static LPCSTR SkipNumber(LPCSTR p)
{
    if (*p && *(p + 1) && (strncmp(p, "0x", 2) == 0 || strncmp(p, "0X", 2) == 0))
    { // test for hex number
        p = p + 2;
        while (*p)
        {
            if (!IsHex(*p))
                break;
            p++;
        }
        return p;
    }
    else
    {
        while (*p)
        {
            if (!IsDigit(*p))
                break;
            p++;
        }
        return p;
    }
}

static LPCSTR WordNext(LPCSTR pszBuf, bool bWordbreak)
{
    assert(pszBuf);
    LPCSTR p = CharNextA(pszBuf);
    if (!bWordbreak)
        return p;
    LPCSTR pWord = SkipWord(pszBuf);
    if (pWord > pszBuf)
        return pWord;
    LPCSTR pNum = SkipNumber(pszBuf);
    if (pNum > pszBuf)
        return pNum;
    return p;
}

// 宽度直接取整行 shaping 的 advance（CoreText 的 advance 是小数），不再逐字符建
// CTLine 累加：后者每次都要新建 CTFont/CGColor/CFString/CTLine 一整条对象链，
// 且逐字累加会丢掉 kerning/连字，与 GetTextExtentPoint32A 的整行测量不一致。
// pFracWid 非空时输出未取整的浮点宽度，供 DrawMultiLine 做无精度损失的折行累加。
static SIZE OnMeasureText(HDC hdc, LPCSTR pszBuf, int cchText, double *pFracWid = NULL)
{
    SIZE ret = { 0, 0 };
    CGFloat ascent = 0, descent = 0, advance = 0;
    CTLineRef line = CreateCTLineWithDC(hdc, pszBuf, cchText, &ascent, &descent, &advance);
    if (!line)
    {
        if (pFracWid)
            *pFracWid = 0;
        ret.cy = 16;
        return ret;
    }
    CFRelease(line);
    ret.cx = (LONG)advance;
    if (pFracWid)
        *pFracWid = (double)advance;
    ret.cy = (LONG)(ascent + descent);
    return ret;
}

static void DrawTextDecLines(HDC hdc, double ascent, double descent, LPCSTR str, int len, int x, int y, double x_bearing, double x_advance)
{
    const LOGFONT *lf = (const LOGFONT *)GetGdiObjPtr(hdc->hfont);
    assert(lf);
    if (lf->lfStrikeOut || lf->lfUnderline)
    {
        if(!hdc->cgCtx) return;
        CGContextRef ctx = hdc->cgCtx;
        HPEN pen = CreatePen(PS_SOLID, 1, GetTextColor(hdc));
        ApplyPen(hdc, pen, 0, 0, 0, 0);
        double penWid = 1;
        COLORREF penCol = GetTextColor(hdc);
        CGContextSetRGBStrokeColor(ctx, GetRValue(penCol)/255.0, GetGValue(penCol)/255.0, GetBValue(penCol)/255.0, GetAValue(penCol)/255.0);
        // ApplyRop2 after all source color setup so rop2 has highest priority.
        ApplyRop2(ctx, hdc->rop2);
        CGContextSetLineWidth(ctx, 1.0);
        CGContextBeginPath(ctx);
        if (lf->lfStrikeOut)
        {
            double y_line = y + (ascent + descent) / 2.0;
            CGContextMoveToPoint(ctx, x + x_bearing, y_line);
            CGContextAddLineToPoint(ctx, x + x_advance, y_line);
        }
        if (lf->lfUnderline)
        {
            double y_line = y + ascent + descent + 1;
            CGContextMoveToPoint(ctx, x + x_bearing, y_line);
            CGContextAddLineToPoint(ctx, x + x_advance, y_line);
        }
        CGContextStrokePath(ctx);
        DeleteObject(pen);
    }
}

// 用调用方量好（或内部新建）的一条 CTLine 完成单行绘制，不重复 shaping。
static void DrawSingleLineMetrics(HDC hdc, const CTLineMetrics &m, LPCSTR pszBuf, int iBegin, int cchText,
                                  LPRECT pRect, UINT uFormat)
{
    CGContextRef ctx = hdc->cgCtx;
    double x_bearing = 0;
    double font_hei = m.ascent + m.descent;
    if (uFormat & DT_CALCRECT)
    {
        pRect->right = pRect->left + (LONG)m.advance;
        pRect->bottom = pRect->top + (LONG)font_hei;
    }
    else
    {
        int drawX = pRect->left;
        int drawY = pRect->top + (int)m.ascent;
        switch (uFormat & (DT_LEFT | DT_CENTER | DT_RIGHT))
        {
        case DT_LEFT:
            drawX = pRect->left;
            break;
        case DT_CENTER:
            drawX = pRect->left + (pRect->right - pRect->left - (int)m.advance) / 2;
            break;
        case DT_RIGHT:
            drawX = pRect->right - (int)m.advance;
            break;
        }
        CGContextSaveGState(ctx);
        CGContextSetTextMatrix(ctx, CGAffineTransformMake(1, 0, 0, -1, drawX, drawY));
        if (m.line)
            CTLineDraw(m.line, ctx);
        DrawTextDecLines(hdc, m.ascent, m.descent, pszBuf + iBegin, cchText, drawX, pRect->top, x_bearing, m.advance);
        CGContextRestoreGState(ctx);
    }
}

static void DrawSingleLine(HDC hdc, LPCSTR pszBuf, int iBegin, int cchText, LPRECT pRect, UINT uFormat)
{
    if(!hdc->cgCtx) return;
    CTLineMetrics m = MeasureCTLine(hdc, pszBuf + iBegin, cchText);
    DrawSingleLineMetrics(hdc, m, pszBuf, iBegin, cchText, pRect, uFormat);
    ReleaseCTLineMetrics(m);
}

#define DT_ELLIPSIS (DT_PATH_ELLIPSIS | DT_END_ELLIPSIS | DT_WORD_ELLIPSIS)
#define CH_ELLIPSIS "..."

// 参照 cairo.gdi 的 drawLineEndWithEllipsis：当文本宽度超过 pRect 宽度时，
// 在末尾以省略号 "..." 截断显示；未超长时退化为普通单行绘制。
// pMeasured 非空时复用调用方量好的整行结果，连"放得下"这条常态路径也不再 shape。
// 返回实际绘制的文本宽度（含省略号）。
static int DrawSingleLineWithEllipsis(HDC hdc, LPCSTR pszBuf, int iBegin, int cchText, LPRECT pRect, UINT uFormat,
                                      const CTLineMetrics *pMeasured = NULL)
{
    if (!hdc->cgCtx)
        return 0;
    int maxWidth = pRect->right - pRect->left;
    CTLineMetrics owned;
    owned.line = NULL;
    owned.ascent = 0;
    owned.descent = 0;
    owned.advance = 0;
    const CTLineMetrics *pm = pMeasured;
    if (!pm)
    {
        owned = MeasureCTLine(hdc, pszBuf + iBegin, cchText);
        pm = &owned;
    }
    if (pm->advance <= maxWidth)
    {
        // 未超长：直接用手上的这条 CTLine 绘制（内部处理 DT_CALCRECT/对齐/下划线）
        DrawSingleLineMetrics(hdc, *pm, pszBuf, iBegin, cchText, pRect, uFormat);
        int ret = (int)pm->advance;
        ReleaseCTLineMetrics(owned);
        return ret;
    }
    // 超长：先扣除省略号宽度，再按"整串一次 shaping"得到的逐字节累计宽度找截断点。
    // 原来这里每字符建一次 CTLine，一次溢出行的成本随字符数线性增长。
    CGFloat ellA = 0, ellD = 0, ellWid = 0;
    CTLineRef ellLine = CreateCTLineWithDC(hdc, CH_ELLIPSIS, 3, &ellA, &ellD, &ellWid);
    if (ellLine)
        CFRelease(ellLine);
    int limit = maxWidth - (int)ellWid;
    if (limit < 0)
        limit = 0;
    std::vector<int> byteWid;
    if (pm->line)
        ComputeByteCumulativeWidths(pm->line, pszBuf + iBegin, cchText, pm->advance, byteWid);
    else
        byteWid.assign(cchText > 0 ? (size_t)cchText : (size_t)0, 0);
    int i = 0;
    while (i < cchText && byteWid[i] <= limit)
        i++;
    // 截断点必须落在字符边界上（byteWid 按字节索引）
    while (i > 0 && i < cchText && (((unsigned char)pszBuf[iBegin + i]) & 0xC0) == 0x80)
        i--;
    int fWid = (i > 0) ? byteWid[i - 1] : 0;
    // 拼接截断文本 + 省略号后按普通单行绘制
    int newLen = i + 3;
    char *pbuf = new char[newLen];
    memcpy(pbuf, pszBuf + iBegin, i);
    memcpy(pbuf + i, CH_ELLIPSIS, 3);
    DrawSingleLine(hdc, pbuf, 0, newLen, pRect, uFormat);
    delete[] pbuf;
    ReleaseCTLineMetrics(owned);
    return fWid + (int)ellWid;
}

#define kDrawText_LineInterval 0

void DrawMultiLine(HDC hdc, LPCSTR pszBuf, int cchText, LPRECT pRect, UINT uFormat)
{
    int i = 0, nLine = 1;
    if (cchText == -1)
        cchText = (int)strlen(pszBuf);
    LPCSTR p1 = pszBuf;
    POINT pt = { pRect->left, pRect->top };
    double ptX = (double)pRect->left; // 行内 x 全程浮点累加，仅输出 extent 时转整数
    SIZE szWord = OnMeasureText(hdc, "A", 1);
    int nLineHei = szWord.cy;
    int nRight = pRect->right;
    int nLineWid = pRect->right - pRect->left;
    if ((uFormat & DT_CALCRECT) && nLineWid < 1)
    {
        // 与 cairo TextLayoutEx::buildLines 一致：DT_CALCRECT 且矩形无有效宽度时
        // 不折行（视宽度为无界），矩形将被撑开为整段文本的 extent
        nRight = pRect->left + 10000;
        nLineWid = 10000;
    }
    pRect->right = pRect->left;

    LPCSTR pLineHead = p1, pLineTail = p1;

    LPCSTR pPrev = NULL;
    while (i < cchText)
    {
        LPCSTR p2 = WordNext(p1, uFormat & DT_WORDBREAK);
        assert(p2 > p1);
        if ((*p1 == _T('\n') && p2))
        {
            if (pLineTail > pLineHead && !(uFormat & DT_CALCRECT))
            {
                RECT rcText = { pRect->left, pt.y, nRight, pt.y + nLineHei };
                DrawSingleLine(hdc, pszBuf, (int)(pLineHead - pszBuf), (int)(pLineTail - pLineHead), &rcText, uFormat);
            }
            pt.y += nLineHei + kDrawText_LineInterval;
            ptX = pRect->left;
            nLine++;
            i += (int)(p2 - p1);
            p1 = p2;
            pLineHead = p2;
            continue;
        }
        if (uFormat & DT_WORDBREAK && *p1 == 0x20 && ptX == pRect->left && (!pPrev || *pPrev != 0x20))
        { // skip the first space for a new line.
            i += (int)(p2 - p1);
            pPrev = p1;
            p1 = p2;
            pLineTail = pLineHead = p2;
            continue;
        }
        double szWordFrac = 0;
        szWord = OnMeasureText(hdc, p1, (int)(p2 - p1), &szWordFrac);
        if (ptX + szWordFrac > nRight)
        { //检测到一行超过边界时还要保证当前行不为空

            if (pLineTail > pLineHead)
            {
                BOOL bVertOverflow = (pt.y + nLineHei + kDrawText_LineInterval > pRect->bottom);
                if (!(uFormat & DT_CALCRECT))
                {
                    RECT rcText = { pRect->left, pt.y, nRight, pt.y + nLineHei };
                    if (bVertOverflow && (uFormat & DT_ELLIPSIS))
                        // 最后一可见行：将当前行及超长词以省略号截断显示
                        DrawSingleLineWithEllipsis(hdc, pszBuf, (int)(pLineHead - pszBuf), (int)(p2 - pLineHead), &rcText, uFormat);
                    else
                        DrawSingleLine(hdc, pszBuf, (int)(pLineHead - pszBuf), (int)(pLineTail - pLineHead), &rcText, uFormat);
                }
                // 显示多行文本时，如果下一行文字的高度超过了文本框，则不再输出下一行文字内容。
                if (bVertOverflow)
                { //将绘制限制在有效区。
                    pLineHead = pLineTail;
                    break;
                }

                pLineHead = p1;

                pt.y += nLineHei + kDrawText_LineInterval;
                ptX = pRect->left;
                nLine++;

                continue;
            }
            else
            { // word is too long to draw in a single line：整词一次 shaping 拿到
              // 逐字节累计宽度后找断点，不再逐字符建 CTLine（旧实现每个字符都要
              // 走一遍 CTFont 缓存与一整条 CF 对象链，且用 CharNextA 依赖 locale）。
                int nWordLen = (int)(p2 - p1);
                std::vector<int> byteWid;
                CGFloat wAscent = 0, wDescent = 0, wAdvance = 0;
                CTLineRef wLine = CreateCTLineWithDCOffsets(hdc, p1, nWordLen, &wAscent, &wDescent, &wAdvance, byteWid);
                if (wLine)
                    CFRelease(wLine);
                if ((int)byteWid.size() < nWordLen)
                    byteWid.assign((size_t)nWordLen, 0); // 取不到字体度量时按零宽消费，与旧实现一致
                int nFit = 0;
                while (nFit < nWordLen && byteWid[nFit] <= nLineWid)
                    nFit++;
                // 断点落在字符边界上（byteWid 按字节索引）
                while (nFit > 0 && nFit < nWordLen && (((unsigned char)p1[nFit]) & 0xC0) == 0x80)
                    nFit--;
                if (nFit == 0)
                { // a line will contain at least one char.
                    nFit = (int)swinx::UTF8CharLength((unsigned char)p1[0]);
                    if (nFit > nWordLen)
                        nFit = nWordLen;
                }
                p2 = p1 + nFit;
                szWordFrac = (nFit > 0) ? byteWid[nFit - 1] : 0;
                szWord.cx = (LONG)szWordFrac;
            }
        }
        ptX += szWordFrac;
        if (ptX > pRect->right && (uFormat & DT_CALCRECT))
            // CoreText 的 advance 是小数，extent 需向上取整以保证足以容纳文本；
            // 若向下截断，调用方按该宽度开窗绘制时行尾字符会因浮点累计超宽被折到下一行
            pRect->right = (LONG)ceil(ptX);
        i += (int)(p2 - p1);
        pPrev = p1;
        pLineTail = p1 = p2;
    }

    if (uFormat & DT_CALCRECT)
    {
        // Win32 DT_CALCRECT：矩形被改写为文本 extent（高度=可见行数*行高）
        pRect->bottom = pt.y + nLineHei;
    }
    else if (pLineTail > pLineHead)
    {
        RECT rcText = { pRect->left, pt.y, nRight, pt.y + nLineHei };
        DrawSingleLine(hdc, pszBuf, (int)(pLineHead - pszBuf), (int)(pLineTail - pLineHead), &rcText, uFormat);
    }
}

int DrawTextW(HDC hdc, LPCWSTR lpchText, int cchText, LPRECT lprc, UINT format)
{
    if (cchText < 0)
        cchText = wcslen(lpchText);
    int len = WideCharToMultiByte(CP_UTF8, 0, lpchText, cchText, nullptr, 0, nullptr, nullptr);
    char *buf = new char[len];
    WideCharToMultiByte(CP_UTF8, 0, lpchText, cchText, buf, len, nullptr, nullptr);
    int nRet = DrawTextA(hdc, buf, len, lprc, format);
    delete[] buf;
    return nRet;
}

int DrawTextA(HDC hdc, LPCSTR pszBuf, int cchText, LPRECT pRect, UINT uFormat)
{
    if (cchText < 0)
        cchText = strlen(pszBuf);
    assert(pRect);
    RECT rc = *pRect;
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    BOOL bCalc = (uFormat & DT_CALCRECT)==DT_CALCRECT;
    BOOL bEllipsis = (uFormat & DT_ELLIPSIS) != 0;
    // 单行只 shape 一次：量出的 CTLine 同时供 DT_CALCRECT、OPAQUE 背景定位和最终
    // 绘制使用，避免原来"量一遍、再为绘制 shape 一遍"（OPAQUE 下还会再多一遍）。
    CTLineMetrics lineMetrics;
    lineMetrics.line = NULL;
    lineMetrics.ascent = 0;
    lineMetrics.descent = 0;
    lineMetrics.advance = 0;
    if (uFormat & DT_SINGLELINE)
        lineMetrics = MeasureCTLine(hdc, pszBuf, cchText);
    if (hdc->bkMode == OPAQUE && !bCalc)
    {
        // Win32: a single-line DrawText fills the background of the text
        // extent only (like TextOut), not the whole format rectangle.
        // Measure the laid-out text first, then place the fill rect the same
        // way the real draw positions the line.
        RECT rcFill = rc;
        if (uFormat & DT_SINGLELINE)
        {
            RECT rcMeasure = rc;
            if (bEllipsis)
                DrawSingleLineWithEllipsis(hdc, pszBuf, 0, cchText, &rcMeasure, uFormat | DT_CALCRECT | DT_NOCLIP, &lineMetrics);
            else
                DrawSingleLineMetrics(hdc, lineMetrics, pszBuf, 0, cchText, &rcMeasure, uFormat | DT_CALCRECT | DT_NOCLIP);
            int w = rcMeasure.right - rcMeasure.left;
            int h = rcMeasure.bottom - rcMeasure.top;
            int left = rc.left, top = rc.top;
            if (uFormat & DT_RIGHT)
                left += (rc.right - rc.left) - w;
            else if (uFormat & DT_CENTER)
                left += ((rc.right - rc.left) - w) / 2;
            if (uFormat & DT_BOTTOM)
                top += (rc.bottom - rc.top) - h;
            else if (uFormat & DT_VCENTER)
                top += ((rc.bottom - rc.top) - h) / 2;
            rcFill.left = left;
            rcFill.top = top;
            rcFill.right = left + w;
            rcFill.bottom = top + h;
        }
        CGContextSaveGState(ctx);
        COLORREF crBk = hdc->crBk;
        CGContextSetRGBFillColor(ctx, GetRValue(crBk)/255.0, GetGValue(crBk)/255.0, GetBValue(crBk)/255.0, GetAValue(crBk)/255.0);
        CGContextFillRect(ctx, CGRectMake((CGFloat)rcFill.left, (CGFloat)rcFill.top,
            (CGFloat)(rcFill.right - rcFill.left), (CGFloat)(rcFill.bottom - rcFill.top)));
        CGContextRestoreGState(ctx);
    }
    CGContextSaveGState(ctx);
    // 裁剪到 pRect（除非 DT_NOCLIP）；参照 cairo.gdi 在绘制前 cairo_clip
    if (!(uFormat & DT_NOCLIP) && !bCalc)
    {
        CGRect clipRect = CGRectMake((CGFloat)pRect->left, (CGFloat)pRect->top,
                                    (CGFloat)(pRect->right - pRect->left),
                                    (CGFloat)(pRect->bottom - pRect->top));
        CGContextClipToRect(ctx, clipRect);
    }
    ApplyFont(hdc);
    const LOGFONT *lf = (const LOGFONT *)GetGdiObjPtr(hdc->hfont);
    assert(lf);
    COLORREF crTxt = hdc->crText;
    CGContextSetRGBFillColor(ctx, GetRValue(crTxt)/255.0, GetGValue(crTxt)/255.0, GetBValue(crTxt)/255.0, GetAValue(crTxt)/255.0);
    if (uFormat & DT_SINGLELINE)
    {
        if (bCalc)
        {
            // 测量：宽度=文本宽，高度=行高，不含垂直对齐偏移（与 cairo 一致）
            if (bEllipsis)
                DrawSingleLineWithEllipsis(hdc, pszBuf, 0, cchText, pRect, uFormat, &lineMetrics);
            else
                DrawSingleLineMetrics(hdc, lineMetrics, pszBuf, 0, cchText, pRect, uFormat);
        }
        else
        {
            int lineSpan = (int)(lineMetrics.ascent + lineMetrics.descent);
            int rectHeight = pRect->bottom - pRect->top;
            int offset = 0;
            if (uFormat & DT_VCENTER)
                offset = (rectHeight - lineSpan) / 2;
            else if (uFormat & DT_BOTTOM)
                offset = rectHeight - lineSpan;
            RECT rcLine = { pRect->left, pRect->top + offset, pRect->right, pRect->bottom };
            if (bEllipsis)
                DrawSingleLineWithEllipsis(hdc, pszBuf, 0, cchText, &rcLine, uFormat, &lineMetrics);
            else
                DrawSingleLineMetrics(hdc, lineMetrics, pszBuf, 0, cchText, &rcLine, uFormat);
        }
        ReleaseCTLineMetrics(lineMetrics);
    }
    else
    {
        DrawMultiLine(hdc, pszBuf, cchText, pRect, uFormat);
    }
    CGContextRestoreGState(ctx);
    return TRUE;
}

COLORREF GetBkColor(HDC hdc)
{
    return hdc->crBk;
}

COLORREF SetBkColor(HDC hdc, COLORREF cr)
{
    COLORREF ret = hdc->crBk;
    hdc->crBk = cr;
    return ret;
}

BOOL WINAPI TextOutW(HDC hdc, int x, int y, LPCWSTR lpString, int c)
{
    std::string str;
    tostring(lpString, c, str);
    return TextOutA(hdc, x, y, str.c_str(), str.length());
}

// Add glyph outlines to the CGContext path (not recordedPath) so that
// EndPath's CGContextCopyPath can capture them, mirroring cairo_glyph_path.
// Also moves the current point to the end of the text (x + x_advance, y),
// mirroring cairo_text_path2's cairo_move_to at end.
static void AddGlyphsToCtxPath(HDC hdc, CTLineRef line, double x, double y, double x_advance)
{
    if (!hdc || !hdc->cgCtx || !line) return;

    CGContextRef ctx = hdc->cgCtx;
    CTFontRef ctFont = CreateCTFontFromDC(hdc);
    if (!ctFont) return;

    CGMutablePathRef workPath = CGPathCreateMutable();
    if (!workPath) {
        CFRelease(ctFont);
        return;
    }

    CFArrayRef runs = CTLineGetGlyphRuns(line);
    if (runs) {
        CFIndex nRuns = CFArrayGetCount(runs);
        for (CFIndex r = 0; r < nRuns; r++) {
            CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, r);
            if (!run) continue;
            CFIndex nGlyphs = CTRunGetGlyphCount(run);
            if (nGlyphs <= 0) continue;

            CFAllocatorRef alloc = NULL;
            CGGlyph *glyphs = (CGGlyph *)CFAllocatorAllocate(alloc, sizeof(CGGlyph)*nGlyphs, 0);
            CGPoint *positions = (CGPoint *)CFAllocatorAllocate(alloc, sizeof(CGPoint)*nGlyphs, 0);
            if (glyphs && positions) {
                CTRunGetGlyphs(run, CFRangeMake(0, nGlyphs), glyphs);
                CTRunGetPositions(run, CFRangeMake(0, nGlyphs), positions);

                for (CFIndex g = 0; g < nGlyphs; g++) {
                    // CoreText glyphs are in y-up coordinates. Map to our
                    // flipped-y user space: X' = x + pos.x + gx,
                    // Y' = y - pos.y - gy.
                    CGAffineTransform t = CGAffineTransformMake(1, 0,
                                                                 0, -1,
                                                                 x + positions[g].x,
                                                                 y - positions[g].y);
                    CGPathRef glyphPath = CTFontCreatePathForGlyph(ctFont, glyphs[g], &t);
                    if (glyphPath) {
                        CGPathAddPath(workPath, NULL, glyphPath);
                        CGPathRelease(glyphPath);
                    }
                }
            }
            if (glyphs) CFAllocatorDeallocate(alloc, glyphs);
            if (positions) CFAllocatorDeallocate(alloc, positions);
        }
    }

    // Add accumulated glyph outlines to the CGContext path.
    CGContextAddPath(ctx, workPath);
    CGPathRelease(workPath);
    CFRelease(ctFont);

    // Move current point to the end of the text so chained text paths and
    // GetCurrentPositionEx behave like cairo_text_path2.
    CGContextMoveToPoint(ctx, x + x_advance, y);
}

BOOL TextOutA(HDC hdc, int x, int y, LPCSTR lpString, int c)
{
    if (c < 0)
        c = strlen(lpString);

    // Return early if no text to draw
    if (c == 0)
        return TRUE;

    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    // Win32: with TA_UPDATECP the x/y parameters are ignored and drawing
    // starts at the current position, which is then advanced by the text
    // width. Without it, the current position is left untouched.
    if (hdc->textAlign & TA_UPDATECP)
    {
        CGPoint cur = CGPointMake(0, 0);
        if (!CGContextIsPathEmpty(ctx))
            cur = CGContextGetPathCurrentPoint(ctx);
        x = (int)cur.x;
        y = (int)cur.y;
    }
    CGFloat ascent = 0, descent = 0, x_advance = 0;
    CTLineRef line = CreateCTLineWithDC(hdc, lpString, c, &ascent, &descent, &x_advance);
    switch (hdc->textAlign & (TA_LEFT | TA_RIGHT | TA_CENTER))
    {
    case TA_RIGHT:
        x -= x_advance;
        break;
    case TA_CENTER:
        x -= x_advance / 2;
        break;
    }
    switch (hdc->textAlign & (TA_BASELINE | TA_BOTTOM | TA_TOP))
    {
    case TA_TOP:
        y += ascent;
        break;
    case TA_BASELINE:
        break;
    case TA_BOTTOM:
        y -= descent;
        break;
    }

    if (hdc->pathRecording)
    {
        // Path mode: add glyph outlines directly to ctx path. A surrounding
        // save/restore would discard the path (CGContextRestoreGState restores
        // the path), so operate outside save/restore — mirroring cairo's
        // cairo_text_path2 which accumulates into the cairo path.
        CGPoint oldPt;
        bool hasOldPt = !CGContextIsPathEmpty(ctx);
        if (hasOldPt)
            oldPt = CGContextGetPathCurrentPoint(ctx);
        CGContextMoveToPoint(ctx, x, y);
        if (line)
            AddGlyphsToCtxPath(hdc, line, x, y, x_advance);
        // Restore the current point unless TA_UPDATECP (Win32 semantics:
        // text output only updates the current position under TA_UPDATECP).
        // Note: TA_NOUPDATECP == 0, so testing it directly is always false.
        if (!(hdc->textAlign & TA_UPDATECP))
        {
            if (hasOldPt)
                CGContextMoveToPoint(ctx, oldPt.x, oldPt.y);
            else
                CGContextMoveToPoint(ctx, 0, 0);
        }
    }
    else
    {
        // Non-path mode: draw text within a save/restore so text matrix and
        // blend mode changes don't leak. CGContextRestoreGState also resets
        // the ctx path/current point to the entry state — mirroring cairo's
        // cairo_save/cairo_restore around cairo_show_text2. Do NOT call
        // CGContextMoveToPoint after restore: it would pollute the ctx path
        // and break subsequent drawing (e.g. Scintilla multi-line text).
        CGContextSaveGState(ctx);
        if (hdc->bkMode == OPAQUE)
        {
            // Inner save/restore isolates the background fill color so it
            // doesn't leak into CTLineDraw / DrawTextDecLines (matches 47bed2e).
            CGContextSaveGState(ctx);
            COLORREF crBk = GetBkColor(hdc);
            CGContextSetRGBFillColor(ctx, GetRValue(crBk)/255.0, GetGValue(crBk)/255.0, GetBValue(crBk)/255.0, GetAValue(crBk)/255.0);
            CGContextFillRect(ctx, CGRectMake(x, y - ascent, x_advance, ascent + descent));
            CGContextRestoreGState(ctx);
        }
        CGContextSetTextMatrix(ctx, CGAffineTransformMake(1, 0, 0, -1, x, y));
        if (line)
            CTLineDraw(line, ctx);
        DrawTextDecLines(hdc, ascent, descent, lpString, c, x, y - ascent, 0, x_advance);
        CGContextRestoreGState(ctx);
        // TA_UPDATECP: advance the current position to the end of the text.
        // Without TA_UPDATECP the save/restore above already leaves the
        // current point untouched, matching Win32.
        if (hdc->textAlign & TA_UPDATECP)
            CGContextMoveToPoint(ctx, x + x_advance, y);
    }
    if (line)
        CFRelease(line);
    return TRUE;
}

static LONG TEXT_TabbedTextOut(HDC hdc, INT x, INT y, LPCSTR lpstr, INT count, INT cTabStops, const INT *lpTabPos, INT nTabOrg, BOOL fDisplayText)
{
    INT defWidth;
    SIZE extent;
    int i, j;
    int start = x;
    TEXTMETRICA tm;

    if (!lpstr || count == 0)
        return 0;
    if (count < 0)
        count = strlen(lpstr);
    if (!lpTabPos)
        cTabStops = 0;

    // Win32: with TA_UPDATECP TabbedTextOut ignores x/y, starts at the
    // current position and updates it to the end of the text when done.
    // (GetTabbedTextExtent passes fDisplayText=FALSE and must not touch CP.)
    UINT oldAlign = 0;
    if (fDisplayText && (hdc->textAlign & TA_UPDATECP))
    {
        CGPoint cur = CGPointMake(0, 0);
        if (hdc->cgCtx && !CGContextIsPathEmpty(hdc->cgCtx))
            cur = CGContextGetPathCurrentPoint(hdc->cgCtx);
        x = (int)cur.x;
        y = (int)cur.y;
        start = x;
        // draw each substring at its computed x0: suspend UPDATECP while
        // emitting chunks, the CP is advanced once at the end
        oldAlign = hdc->textAlign;
        hdc->textAlign = oldAlign & ~TA_UPDATECP;
    }

    GetTextMetricsA(hdc, &tm);

    if (cTabStops == 1)
    {
        defWidth = *lpTabPos;
        cTabStops = 0;
    }
    else
    {
        defWidth = 8 * tm.tmAveCharWidth;
    }

    while (count > 0)
    {
        RECT r;
        INT x0;
        x0 = x;
        r.left = x0;
        /* chop the string into substrings of 0 or more <tabs>
         * possibly followed by 1 or more normal characters */
        for (i = 0; i < count; i++)
            if (lpstr[i] != '\t')
                break;
        for (j = i; j < count; j++)
            if (lpstr[j] == '\t')
                break;
        /* get the extent of the normal character part */
        GetTextExtentPointA(hdc, lpstr + i, j - i, &extent);
        /* and if there is a <tab>, calculate its position */
        if (i)
        {
            /* get x coordinate for the drawing of this string */
            for (; cTabStops >= i; lpTabPos++, cTabStops--)
            {
                if (nTabOrg + abs(*lpTabPos) > x)
                {
                    if (lpTabPos[i - 1] >= 0)
                    {
                        /* a left aligned tab */
                        x0 = nTabOrg + lpTabPos[i - 1];
                        x = x0 + extent.cx;
                        break;
                    }
                    else
                    {
                        /* if tab pos is negative then text is right-aligned
                         * to tab stop meaning that the string extends to the
                         * left, so we must subtract the width of the string */
                        if (nTabOrg - lpTabPos[i - 1] - extent.cx > x)
                        {
                            x = nTabOrg - lpTabPos[i - 1];
                            x0 = x - extent.cx;
                            break;
                        }
                    }
                }
            }
            /* if we have run out of tab stops and we have a valid default tab
             * stop width then round x up to that width */
            if ((cTabStops < i) && (defWidth > 0))
            {
                x0 = nTabOrg + ((x - nTabOrg) / defWidth + i) * defWidth;
                x = x0 + extent.cx;
            }
            else if ((cTabStops < i) && (defWidth < 0))
            {
                x = nTabOrg + ((x - nTabOrg + extent.cx) / -defWidth + i) * -defWidth;
                x0 = x - extent.cx;
            }
        }
        else
            x += extent.cx;

        if (!extent.cy)
            extent.cy = tm.tmHeight;

        if (fDisplayText)
        {
            r.top = y;
            r.right = x;
            r.bottom = y + extent.cy;
            ExtTextOutA(hdc, x0, y, GetBkMode(hdc) == OPAQUE ? ETO_OPAQUE : 0, &r, lpstr + i, j - i, NULL);
        }
        count -= j;
        lpstr += j;
    }

    if (oldAlign)
    {
        // restore UPDATECP and advance the current position to the text end
        hdc->textAlign = oldAlign;
        if (hdc->cgCtx)
            CGContextMoveToPoint(hdc->cgCtx, x, y);
    }

    return MAKELONG(x - start, extent.cy);
}

DWORD WINAPI GetTabbedTextExtentA(HDC hdc,                        // handle to DC
                                  LPCSTR lpString,                // character string
                                  int nCount,                     // number of characters
                                  int nTabPositions,              // number of tab positions
                                  CONST LPINT lpnTabStopPositions // array of tab positions
)
{
    return TEXT_TabbedTextOut(hdc, 0, 0, lpString, nCount, nTabPositions, lpnTabStopPositions, 0, FALSE);
}

DWORD WINAPI GetTabbedTextExtentW(HDC hDC,                        // handle to DC
                                  LPCWSTR lpString,               // character string
                                  int nCount,                     // number of characters
                                  int nTabPositions,              // number of tab positions
                                  CONST LPINT lpnTabStopPositions // array of tab positions
)
{
    std::string str;
    tostring(lpString, nCount, str);
    return GetTabbedTextExtentA(hDC, str.c_str(), str.length(), nTabPositions, lpnTabStopPositions);
}

LONG WINAPI TabbedTextOutA(HDC hdc,                         // handle to DC
                           int X,                           // x-coord of start
                           int Y,                           // y-coord of start
                           LPCSTR lpString,                 // character string
                           int nCount,                      // number of characters
                           int nTabPositions,               // number of tabs in array
                           CONST LPINT lpnTabStopPositions, // array of tab positions
                           int nTabOrigin                   // start of tab expansion
)
{
    return TEXT_TabbedTextOut(hdc, X, Y, lpString, nCount, nTabPositions, lpnTabStopPositions, nTabOrigin, TRUE);
}

LONG WINAPI TabbedTextOutW(HDC hDC,                         // handle to DC
                           int X,                           // x-coord of start
                           int Y,                           // y-coord of start
                           LPCWSTR lpString,                // character string
                           int nCount,                      // number of characters
                           int nTabPositions,               // number of tabs in array
                           CONST LPINT lpnTabStopPositions, // array of tab positions
                           int nTabOrigin                   // start of tab expansion
)
{
    std::string str;
    tostring(lpString, nCount, str);
    return TabbedTextOutA(hDC, X, Y, str.c_str(), str.length(), nTabPositions, lpnTabStopPositions, nTabOrigin);
}

BOOL GetTextExtentPoint32A(HDC hdc, LPCSTR lpString, int c, LPSIZE psizl)
{
    CGFloat ascent = 0, descent = 0, x_advance = 0;
    if (c > 0)
    {
        CTLineRef line = CreateCTLineWithDC(hdc, lpString, c, &ascent, &descent, &x_advance);
        if (line)
            CFRelease(line);
    }
    psizl->cx = x_advance;
    psizl->cy = ascent + descent;
    return TRUE;
}

BOOL GetTextExtentPoint32W(HDC hdc, LPCWSTR lpString, int c, LPSIZE psizl)
{
    std::string str;
    tostring(lpString, c, str);
    return GetTextExtentPoint32A(hdc, str.c_str(), str.length(), psizl);
}

BOOL WINAPI GetTextExtentExPointA(HDC hdc, LPCSTR lpszString, int cchString, int nMaxExtent, LPINT lpnFit, LPINT lpnDx, LPSIZE psizl)
{
    if (!lpnFit && !lpnDx)
        return GetTextExtentPoint32A(hdc, lpszString, cchString, psizl);
    if (cchString < 0)
    {
        // Win32 rejects a negative count; do not touch the outputs
        if (lpnFit)
            *lpnFit = 0;
        return TRUE;
    }
    CGFloat ascent = 0, descent = 0, advance = 0;
    // 一次 shaping 拿到整串宽度与逐字节累计宽度：原来每个字符建一次 CTLine，
    // 长串时固定开销（CTFont 缓存锁 + 一条 CF 对象链）远大于度量本身。
    std::vector<int> byteWid;
    CTLineRef line = CreateCTLineWithDCOffsets(hdc, lpszString, cchString, &ascent, &descent, &advance, byteWid);
    if ((int)byteWid.size() < cchString)
        byteWid.assign((size_t)cchString, 0); // 取不到字体度量时按零宽处理
    // gdi32 decides the fit from the integer cumulative widths it also writes to
    // lpnDx: a character whose (truncated) advance equals nMaxExtent still fits.
    int fit = 0; // bytes that fit
    while (fit < cchString && byteWid[fit] <= nMaxExtent)
        fit++;
    // byteWid 按字节索引且同一字符的各字节同值，断点天然在字符边界；对畸形
    // UTF-8 再退一次，避免返回半个字符
    while (fit > 0 && fit < cchString && (((unsigned char)lpszString[fit]) & 0xC0) == 0x80)
        fit--;
    if (lpnFit)
        *lpnFit = fit;
    if (lpnDx)
    {
        // GDI fills lpnDx for the fitting prefix only; the tail stays as-is
        for (int i = 0; i < fit; i++)
            lpnDx[i] = byteWid[i];
    }
    // As in gdi32, psizl->cx is always the width of the whole string; nMaxExtent
    // only limits how many lpnDx entries are written.
    psizl->cx = (LONG)advance;
    psizl->cy = line ? (LONG)(ascent + descent) : 16;
    if (line)
        CFRelease(line);
    return TRUE;
}

BOOL WINAPI GetTextExtentExPointW(HDC hdc, LPCWSTR lpszString, int cchString, int nMaxExtent, LPINT lpnFit, LPINT lpnDx, LPSIZE psizl)
{
    if (!lpnFit && !lpnDx)
        return GetTextExtentPoint32W(hdc, lpszString, cchString, psizl);
    if (cchString < 0)
    {
        if (lpnFit)
            *lpnFit = 0;
        return TRUE;
    }
    std::string str;
    tostring(lpszString, cchString, str);
    const char *lpszStringA = str.c_str();
    int cchStringA = (int)str.length();
    CGFloat ascent = 0, descent = 0, advance = 0;
    std::vector<int> byteWid;
    CTLineRef line = CreateCTLineWithDCOffsets(hdc, lpszStringA, cchStringA, &ascent, &descent, &advance, byteWid);
    if ((int)byteWid.size() < cchStringA)
        byteWid.assign((size_t)cchStringA, 0);
    int fitBytes = 0;
    while (fitBytes < cchStringA && byteWid[fitBytes] <= nMaxExtent)
        fitBytes++;
    // 把 UTF-8 字节断点映射回 WCHAR 下标（补充平面在 WCHAR 里占两个），
    // 同时按字符写入 lpnDx 的拟合前缀
    int i = 0, iW = 0;
    while (i < fitBytes)
    {
        int chLen = (int)swinx::UTF8CharLength((unsigned char)lpszStringA[i]);
        if (chLen > cchStringA - i)
            chLen = cchStringA - i;
        int wChars = (iW < cchString) ? (int)swinx::WideCharLength(lpszString[iW]) : 0;
        if (wChars < 1 && iW < cchString)
            wChars = 1;
        if (iW + wChars > cchString)
            wChars = cchString - iW;
        if (lpnDx)
        {
            for (int j = 0; j < wChars; j++)
                lpnDx[iW + j] = byteWid[i + chLen - 1];
        }
        i += chLen;
        iW += wChars;
    }
    if (lpnFit)
        *lpnFit = iW;
    // psizl->cx is always the whole-string width (truncated like gdi32's
    // integer A-widths), never limited by nMaxExtent.
    psizl->cx = (LONG)advance;
    psizl->cy = line ? (LONG)(ascent + descent) : 16;
    if (line)
        CFRelease(line);
    return TRUE;
}

/* the various registry keys that are used to store parameters */
enum parameter_key
{
    COLORS_KEY,
    DESKTOP_KEY,
    KEYBOARD_KEY,
    MOUSE_KEY,
    METRICS_KEY,
    SOUND_KEY,
    VERSION_KEY,
    SHOWSOUNDS_KEY,
    KEYBOARDPREF_KEY,
    SCREENREADER_KEY,
    AUDIODESC_KEY,
    NB_PARAM_KEYS
};
struct sysparam_entry
{
};

struct sysparam_rgb_entry
{
    enum parameter_key base_key;
    const char *regval;
    COLORREF val;
};

static struct sysparam_rgb_entry system_colors[] = {
#define RGB_ENTRY(name, val, reg) \
    {                             \
        COLORS_KEY, reg, (val)    \
    }
    RGB_ENTRY(COLOR_SCROLLBAR, RGB(200, 200, 200), "Scrollbar"),
    RGB_ENTRY(COLOR_BACKGROUND, RGB(0, 0, 0), "Background"),
    RGB_ENTRY(COLOR_ACTIVECAPTION, RGB(153, 180, 209), "ActiveTitle"),
    RGB_ENTRY(COLOR_INACTIVECAPTION, RGB(191, 205, 219), "InactiveTitle"),
    RGB_ENTRY(COLOR_MENU, RGB(240, 240, 240), "Menu"),
    RGB_ENTRY(COLOR_WINDOW, RGB(255, 255, 255), "Window"),
    RGB_ENTRY(COLOR_WINDOWFRAME, RGB(100, 100, 100), "WindowFrame"),
    RGB_ENTRY(COLOR_MENUTEXT, RGB(0, 0, 0), "MenuText"),
    RGB_ENTRY(COLOR_WINDOWTEXT, RGB(0, 0, 0), "WindowText"),
    RGB_ENTRY(COLOR_CAPTIONTEXT, RGB(0, 0, 0), "TitleText"),
    RGB_ENTRY(COLOR_ACTIVEBORDER, RGB(180, 180, 180), "ActiveBorder"),
    RGB_ENTRY(COLOR_INACTIVEBORDER, RGB(244, 247, 252), "InactiveBorder"),
    RGB_ENTRY(COLOR_APPWORKSPACE, RGB(171, 171, 171), "AppWorkSpace"),
    RGB_ENTRY(COLOR_HIGHLIGHT, RGB(0, 120, 215), "Hilight"),
    RGB_ENTRY(COLOR_HIGHLIGHTTEXT, RGB(255, 255, 255), "HilightText"),
    RGB_ENTRY(COLOR_BTNFACE, RGB(240, 240, 240), "ButtonFace"),
    RGB_ENTRY(COLOR_BTNSHADOW, RGB(160, 160, 160), "ButtonShadow"),
    RGB_ENTRY(COLOR_GRAYTEXT, RGB(109, 109, 109), "GrayText"),
    RGB_ENTRY(COLOR_BTNTEXT, RGB(0, 0, 0), "ButtonText"),
    RGB_ENTRY(COLOR_INACTIVECAPTIONTEXT, RGB(0, 0, 0), "InactiveTitleText"),
    RGB_ENTRY(COLOR_BTNHIGHLIGHT, RGB(255, 255, 255), "ButtonHilight"),
    RGB_ENTRY(COLOR_3DDKSHADOW, RGB(105, 105, 105), "ButtonDkShadow"),
    RGB_ENTRY(COLOR_3DLIGHT, RGB(227, 227, 227), "ButtonLight"),
    RGB_ENTRY(COLOR_INFOTEXT, RGB(0, 0, 0), "InfoText"),
    RGB_ENTRY(COLOR_INFOBK, RGB(255, 255, 225), "InfoWindow"),
    RGB_ENTRY(COLOR_ALTERNATEBTNFACE, RGB(0, 0, 0), "ButtonAlternateFace"),
    RGB_ENTRY(COLOR_HOTLIGHT, RGB(0, 102, 204), "HotTrackingColor"),
    RGB_ENTRY(COLOR_GRADIENTACTIVECAPTION, RGB(185, 209, 234), "GradientActiveTitle"),
    RGB_ENTRY(COLOR_GRADIENTINACTIVECAPTION, RGB(215, 228, 242), "GradientInactiveTitle"),
    RGB_ENTRY(COLOR_MENUHILIGHT, RGB(51, 153, 255), "MenuHilight"),
    RGB_ENTRY(COLOR_MENUBAR, RGB(240, 240, 240), "MenuBar")
#undef RGB_ENTRY
};

COLORREF GetSysColor(int i)
{
    if (i >= 0 && i < ARRAYSIZE(system_colors))
        return system_colors[i].val;
    return RGBA(255, 255, 255, 255);
}

class SysColorBrush {
  public:
    SysColorBrush()
    {
        for (int i = 0; i <= COLOR_MENUBAR; i++)
        {
            hSysColorBr[i] = CreateSolidBrush(system_colors[i].val);
        }
    }
    ~SysColorBrush()
    {
        for (int i = 0; i <= COLOR_MENUBAR; i++)
        {
            DeleteObject(hSysColorBr[i]);
        }
    }

    HBRUSH hSysColorBr[COLOR_MENUBAR + 1];
};

HBRUSH GetSysColorBrush(int i)
{
    static SysColorBrush sysColorBrs;
    if (i < 0 || i > COLOR_MENUBAR)
        return nullptr;
    return sysColorBrs.hSysColorBr[i];
}

class SysColorPen {
  public:
    SysColorPen()
    {
        for (int i = 0; i <= COLOR_MENUBAR; i++)
        {
            hSysColorPen[i] = CreatePen(PS_SOLID, 1, system_colors[i].val);
        }
    }
    ~SysColorPen()
    {
        for (int i = 0; i <= COLOR_MENUBAR; i++)
        {
            DeleteObject(hSysColorPen[i]);
        }
    }

    HPEN hSysColorPen[COLOR_MENUBAR + 1];
};

HPEN GetSysColorPen(int i)
{
    static SysColorPen sysColorPens;
    if (i < 0 || i > COLOR_MENUBAR)
        return nullptr;
    return sysColorPens.hSysColorPen[i];
}

// Standard stock brushes (created via CreateSolidBrush, same lifecycle pattern as GetSysColorBrush)
class StockBrush {
  public:
    StockBrush()
    {
        hStockBr[0] = CreateSolidBrush(RGBA(255, 255, 255, 255)); // WHITE_BRUSH
        hStockBr[1] = CreateSolidBrush(RGBA(192, 192, 192, 255)); // LTGRAY_BRUSH
        hStockBr[2] = CreateSolidBrush(RGBA(128, 128, 128, 255)); // GRAY_BRUSH
        hStockBr[3] = CreateSolidBrush(RGBA(64, 64, 64, 255));   // DKGRAY_BRUSH
        hStockBr[4] = CreateSolidBrush(RGBA(0, 0, 0, 255));     // BLACK_BRUSH
    }
    ~StockBrush()
    {
        for (int i = 0; i < 5; i++)
        {
            DeleteObject(hStockBr[i]);
        }
    }

    HBRUSH hStockBr[5];
};

static HBRUSH GetStockBrush(int i)
{
    static StockBrush stockBrs;
    int idx = -1;
    switch (i)
    {
    case WHITE_BRUSH:  idx = 0; break;
    case LTGRAY_BRUSH: idx = 1; break;
    case GRAY_BRUSH:   idx = 2; break;
    case DKGRAY_BRUSH: idx = 3; break;
    case BLACK_BRUSH:  idx = 4; break;
    }
    if (idx < 0) return nullptr;
    return stockBrs.hStockBr[idx];
}

HGDIOBJ GetStockObject(int i)
{
    switch (i)
    {
    case NULL_BITMAP:
    {
        static _Handle bmp(OBJ_BITMAP, nullptr, nullptr);
        return &bmp;
    }
    case NULL_BRUSH:
    {
        static LOGBRUSH log;
        log.lbStyle = BS_NULL;
        log.lbColor = RGBA(0, 0, 0, 0);
        static _Handle br(OBJ_BRUSH, &log, nullptr);
        return &br;
    }
    case WHITE_BRUSH:
    case LTGRAY_BRUSH:
    case GRAY_BRUSH:
    case DKGRAY_BRUSH:
    case BLACK_BRUSH:
    {
        return (HGDIOBJ)GetStockBrush(i);
    }
    case NULL_PEN:
    {
        static LOGPEN log;
        log.lopnStyle = PS_NULL;
        log.lopnWidth.x = 0;
        static _Handle pen(OBJ_PEN, &log, nullptr);
        return &pen;
    }
    case BLACK_PEN:
    {
        static LOGPEN log;
        log.lopnStyle = PS_SOLID;
        log.lopnWidth.x = 1;
        log.lopnColor = RGBA(0, 0, 0, 255);
        static _Handle pen(OBJ_PEN, &log, nullptr);
        return &pen;
    }
    case WHITE_PEN:
    {
        static LOGPEN log;
        log.lopnStyle = PS_SOLID;
        log.lopnWidth.x = 1;
        log.lopnColor = RGBA(255, 255, 255, 255);
        static _Handle pen(OBJ_PEN, &log, nullptr);
        return &pen;
    }
    case SYSTEM_FONT:
    case DEFAULT_GUI_FONT:
    {
        static LOGFONTA lf = { 0 };
#ifdef _WIN32
        strcpy(lf.lfFaceName, "宋体");
#else
        strcpy(lf.lfFaceName, "simsun");
#endif //_WIN32
        lf.lfHeight = 20;
        lf.lfWeight = 400;
        static _Handle font(OBJ_FONT, &lf, nullptr);
        return &font;
    }
    }
    return HGDIOBJ(0);
}

BOOL Rectangle(HDC hdc, int left, int top, int right, int bottom)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    double wid = right - left, hei = bottom - top;

    // Build path in user coordinates (save/restore for CTM-isolation, path survives)
    CGContextSaveGState(ctx);
    if (hdc->pathRecording)
    {
        // Win32 Rectangle() records the path with the right/bottom edges
        // excluded: PathToRegion(Rectangle(100,100,200,200)) yields the
        // region box (100,100,199,199) (verified on real Windows)
        CGContextAddRect(ctx, CGRectMake(left, top, wid - 1, hei - 1));
    }
    else
    {
        CGContextAddRect(ctx, CGRectMake(left, top, wid, hei));
    }
    CGContextRestoreGState(ctx);

    if (hdc->pathRecording)
    {
        return TRUE;
    }
    CGContextSaveGState(ctx);
    DrawPathFillStroke(ctx, hdc, wid, hei, left, top);
    CGContextRestoreGState(ctx);
    return TRUE;
}

static void addRoundRectToPath(CGMutablePathRef path, CGRect rect, double rx, double ry)
{
    if (rx <= 0.0 || ry <= 0.0)
    {
        CGPathAddRect(path, NULL, rect);
        return;
    }
    double x = CGRectGetMinX(rect);
    double y = CGRectGetMinY(rect);
    double w = CGRectGetWidth(rect);
    double h = CGRectGetHeight(rect);
    double max_x = x + w;
    double max_y = y + h;
    CGPathMoveToPoint(path, NULL, x + rx, y);
    CGPathAddArcToPoint(path, NULL, max_x, y, max_x, y + ry, rx);
    CGPathAddArcToPoint(path, NULL, max_x, max_y, max_x - rx, max_y, ry);
    CGPathAddArcToPoint(path, NULL, x, max_y, x, max_y - ry, rx);
    CGPathAddArcToPoint(path, NULL, x, y, x + rx, y, ry);
    CGPathCloseSubpath(path);
}

static void addRoundRectToContext(CGContextRef ctx, CGRect rect, double rx, double ry)
{
    if (rx <= 0.0 || ry <= 0.0)
    {
        CGContextAddRect(ctx, rect);
        return;
    }
    double x = CGRectGetMinX(rect);
    double y = CGRectGetMinY(rect);
    double w = CGRectGetWidth(rect);
    double h = CGRectGetHeight(rect);
    double max_x = x + w;
    double max_y = y + h;
    CGContextMoveToPoint(ctx, x + rx, y);
    CGContextAddArcToPoint(ctx, max_x, y, max_x, y + ry, rx);
    CGContextAddArcToPoint(ctx, max_x, max_y, max_x - rx, max_y, ry);
    CGContextAddArcToPoint(ctx, x, max_y, x, max_y - ry, rx);
    CGContextAddArcToPoint(ctx, x, y, x + rx, y, ry);
    CGContextClosePath(ctx);
}

BOOL RoundRect(HDC hdc, int left, int top, int right, int bottom, int width, int height)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    double wid = right - left, hei = bottom - top;
    double rx = width / 2.0, ry = height / 2.0;
    CGRect rc = CGRectMake(left, top, wid, hei);

    // Build path in user coordinates (save/restore for CTM-isolation, path survives)
    CGContextSaveGState(ctx);
    addRoundRectToContext(ctx, rc, rx, ry);
    CGContextRestoreGState(ctx);

    if (hdc->pathRecording)
    {
        return TRUE;
    }
    CGContextSaveGState(ctx);
    DrawPathFillStroke(ctx, hdc, wid, hei, left, top);
    CGContextRestoreGState(ctx);
    return TRUE;
}

int SetPolyFillMode(HDC hdc, int mode)
{
    int ret = hdc->polyFillMode;
    hdc->polyFillMode = mode;
    return ret;
}

BOOL Polyline(HDC hdc, const POINT *apt, int cpt)
{
    if(!hdc->cgCtx || cpt < 2) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (hdc->pathRecording)
    {
        CGContextMoveToPoint(ctx, apt[0].x, apt[0].y);
        for (int i = 1; i < cpt; i++)
        {
            CGContextAddLineToPoint(ctx, apt[i].x, apt[i].y);
        }
        return TRUE;
    }
    CGContextSaveGState(ctx);
    CGContextBeginPath(ctx);
    CGContextMoveToPoint(ctx, apt[0].x, apt[0].y);
    for (int i = 1; i < cpt; i++)
    {
        CGContextAddLineToPoint(ctx, apt[i].x, apt[i].y);
    }
    double x1, y1, x2, y2;
    x1 = x2 = apt[0].x; y1 = y2 = apt[0].y;
    for(int i = 1; i < cpt; i++)
    {
        if(apt[i].x < x1) x1 = apt[i].x;
        if(apt[i].x > x2) x2 = apt[i].x;
        if(apt[i].y < y1) y1 = apt[i].y;
        if(apt[i].y > y2) y2 = apt[i].y;
    }
    DrawPathStroke(ctx, hdc, x2-x1, y2-y1, x1, y1);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL PolyBezier(HDC hdc, const POINT *apt, DWORD cpt)
{
    if(!hdc->cgCtx || !apt || cpt < 4) return FALSE;
    if ((cpt - 1) % 3 != 0) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (hdc->pathRecording)
    {
        CGContextMoveToPoint(ctx, apt[0].x, apt[0].y);
        for (DWORD i = 1; i < cpt; i += 3)
        {
            if (i + 2 >= cpt) break;
            CGContextAddCurveToPoint(ctx, apt[i].x, apt[i].y, apt[i+1].x, apt[i+1].y, apt[i+2].x, apt[i+2].y);
        }
        return TRUE;
    }
    CGContextSaveGState(ctx);
    CGContextBeginPath(ctx);
    CGContextMoveToPoint(ctx, apt[0].x, apt[0].y);
    for (DWORD i = 1; i < cpt; i += 3)
    {
        if (i + 2 >= cpt) break;
        CGContextAddCurveToPoint(ctx, apt[i].x, apt[i].y, apt[i+1].x, apt[i+1].y, apt[i+2].x, apt[i+2].y);
    }
    double x1, y1, x2, y2;
    x1 = x2 = apt[0].x; y1 = y2 = apt[0].y;
    for(DWORD i = 1; i < cpt; i++)
    {
        if(apt[i].x < x1) x1 = apt[i].x;
        if(apt[i].x > x2) x2 = apt[i].x;
        if(apt[i].y < y1) y1 = apt[i].y;
        if(apt[i].y > y2) y2 = apt[i].y;
    }
    DrawPathStroke(ctx, hdc, x2-x1, y2-y1, x1, y1);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL PolyBezierTo(HDC hdc, const POINT *apt, DWORD cpt)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (!apt || cpt < 3)
        return FALSE;
    if (cpt % 3 != 0)
        return FALSE;

    if (hdc->pathRecording)
    {
        for (DWORD i = 0; i < cpt; i += 3)
        {
            if (i + 2 >= cpt)
                break;
            CGContextAddCurveToPoint(ctx, apt[i].x, apt[i].y,
                                 apt[i + 1].x, apt[i + 1].y,
                                 apt[i + 2].x, apt[i + 2].y);
        }
        return TRUE;
    }

    if (!CGContextIsPathEmpty(ctx) == false)
        return FALSE;

    for (DWORD i = 0; i < cpt; i += 3)
    {
        if (i + 2 >= cpt)
            break;
        CGContextAddCurveToPoint(ctx, apt[i].x, apt[i].y,
                                 apt[i + 1].x, apt[i + 1].y,
                                 apt[i + 2].x, apt[i + 2].y);
    }

    CGPoint finalPt = CGContextGetPathCurrentPoint(ctx);
    CGRect bb = CGContextGetPathBoundingBox(ctx);
    double x1=bb.origin.x, y1=bb.origin.y, x2=bb.origin.x+bb.size.width, y2=bb.origin.y+bb.size.height;
    CGContextSaveGState(ctx);
    DrawPathStroke(ctx, hdc, x2-x1, y2-y1, x1, y1);
    CGContextRestoreGState(ctx);
    CGContextMoveToPoint(ctx, finalPt.x, finalPt.y);
    return TRUE;
}

int ClearRect(HDC hdc, const RECT *lprc, COLORREF cr)
{
    if(!hdc->cgCtx) return 0;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    double wid = lprc->right - lprc->left, hei = lprc->bottom - lprc->top;
    CGRect rc = CGRectMake(lprc->left, lprc->top, wid, hei);
    CairoColor cr2(cr);
    CGContextSetRGBFillColor(ctx, cr2.r, cr2.g, cr2.b, cr2.a);
    CGContextSetBlendMode(ctx, kCGBlendModeCopy);
    CGContextFillRect(ctx, rc);
    CGContextRestoreGState(ctx);
    return 1;
}

int FillRect(HDC hdc, const RECT *lprc, HBRUSH hbr)
{
    int ret = 0;
    if(!hdc->cgCtx) return 0;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    double wid = lprc->right - lprc->left, hei = lprc->bottom - lprc->top;
    BrushKind brushKind = kBrushColor;
    void *patternObj = nullptr;
    if (ApplyBrush(hdc, hbr, wid, hei, lprc->left, lprc->top, &brushKind, &patternObj))
    {
        ApplyRop2(ctx, hdc->rop2);
        if (brushKind == kBrushShading)
        {
            GradientDrawInfo *gdi = (GradientDrawInfo *)patternObj;
            CGContextSaveGState(ctx);
            CGContextClipToRect(ctx, CGRectMake(lprc->left, lprc->top, wid, hei));
            if (gdi->isRadial)
                CGContextDrawRadialGradient(ctx, gdi->gradient, gdi->p0, gdi->r0, gdi->p1, gdi->r1, 0);
            else
                CGContextDrawLinearGradient(ctx, gdi->gradient, gdi->p0, gdi->p1, 0);
            CGContextRestoreGState(ctx);
        }
        else
        {
            CGContextFillRect(ctx, CGRectMake(lprc->left, lprc->top, wid, hei));
        }
        ret = 1;
    }
    CGContextRestoreGState(ctx);
    return ret;
}

int FrameRect(HDC hdc, const RECT *lprc, HBRUSH hbr)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    double rc_wid = lprc->right - lprc->left, rc_hei = lprc->bottom - lprc->top;
    ApplyPen(hdc, (HPEN)hdc->pen, rc_wid, rc_hei, lprc->left, lprc->top);
    ApplyRop2(ctx, hdc->rop2);
    CGContextStrokeRect(ctx, CGRectMake(lprc->left, lprc->top, rc_wid, rc_hei));
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL InvertRect(HDC hdc, const RECT *lprc)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    ApplyRop2(ctx,R2_NOT);
    CGContextFillRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL MoveToEx(HDC hdc, int x, int y, LPPOINT lpPoint)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (lpPoint)
    {
        if (!CGContextIsPathEmpty(ctx)) {
            CGPoint cur = CGContextGetPathCurrentPoint(ctx);
            lpPoint->x = (int)cur.x;
            lpPoint->y = (int)cur.y;
        } else {
            lpPoint->x = 0;
            lpPoint->y = 0;
        }
    }
    CGContextMoveToPoint(ctx, x, y);
    return TRUE;
}

BOOL GetCurrentPositionEx(HDC hdc, LPPOINT lpPoint)
{
    if(!hdc->cgCtx || !lpPoint) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (!CGContextIsPathEmpty(ctx)) {
        CGPoint cur = CGContextGetPathCurrentPoint(ctx);
        lpPoint->x = (int)cur.x;
        lpPoint->y = (int)cur.y;
    } else {
        lpPoint->x = 0;
        lpPoint->y = 0;
    }
    return TRUE;
}

BOOL LineTo(HDC hdc, int nXEnd, int nYEnd)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextAddLineToPoint(ctx, nXEnd, nYEnd);
    if (hdc->pathRecording)
    {
        return TRUE;
    }
    CGContextSaveGState(ctx);
    CGRect rcBox = CGContextGetPathBoundingBox(ctx);
    DrawPathStroke(ctx, hdc, rcBox.size.width,rcBox.size.height,rcBox.origin.x,rcBox.origin.y);
    CGContextRestoreGState(ctx);
    CGContextMoveToPoint(ctx, nXEnd, nYEnd);
    return TRUE;
}

BOOL Ellipse(HDC hdc, int left, int top, int right, int bottom)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    double wid = right - left, hei = bottom - top;
    double cx = (left + right) / 2.0;
    double cy = (top + bottom) / 2.0;

    // Build ellipse path in user coordinates - path survives save/restore of CTM
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, cx, cy);
    CGContextScaleCTM(ctx, wid, hei);
    CGContextMoveToPoint(ctx, 0.5, 0);
    CGContextAddArc(ctx, 0, 0, 0.5, 0, M_PI * 2, false);
    CGContextRestoreGState(ctx);

    // If recording path, we're done
    if (hdc->pathRecording)
    {
        return TRUE;
    }
    CGContextSaveGState(ctx);
    DrawPathFillStroke(ctx, hdc, wid, hei, left, top);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL Pie(HDC hdc, int x1, int y1, int x2, int y2, int x3, int y3, int x4, int y4)
{
    double wid = x2 - x1;
    double hei = y2 - y1;
    if (wid == 0 || hei == 0)
        return FALSE;
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    double cx = (x1 + x2) / 2.0;
    double cy = (y1 + y2) / 2.0;
    double dx3 = (double)(x3 - cx) / wid;
    double dx4 = (double)(x4 - cx) / wid;
    double dy3 = (double)(y3 - cy) / hei;
    double dy4 = (double)(y4 - cy) / hei;
    // Match cairo: arc1=atan2(y3,x3), arc2=atan2(y4,x4); cairo arc(arc2, arc1) CCW
    double arc_start = atan2(dy4, dx4);  // start (matches cairo arc2)
    double arc_end   = atan2(dy3, dx3);  // end   (matches cairo arc1)

    // Build pie path in user coordinates (path survives save/restore)
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, cx, cy);
    CGContextScaleCTM(ctx, wid, hei);
    CGContextMoveToPoint(ctx, 0, 0);
    CGContextAddLineToPoint(ctx, dx4, dy4);
    CGContextAddArc(ctx, 0, 0, 0.5, arc_start, arc_end, false); // false = CCW, same as cairo
    CGContextClosePath(ctx);
    CGContextRestoreGState(ctx);

    // If recording path, we're done
    if (hdc->pathRecording)
    {
        return TRUE;
    }

    CGContextSaveGState(ctx);
    DrawPathFillStroke(ctx, hdc, wid, hei, x1, y1);
    CGContextRestoreGState(ctx);
    return TRUE;
}
BOOL Arc(HDC hdc, int x1, int y1, int x2, int y2, int x3, int y3, int x4, int y4)
{
    double wid = x2 - x1;
    double hei = y2 - y1;
    if (wid == 0 || hei == 0)
        return FALSE;
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    double cx = (x1 + x2) / 2.0;
    double cy = (y1 + y2) / 2.0;
    double dx3 = (double)(x3 - cx) / wid;
    double dx4 = (double)(x4 - cx) / wid;
    double dy3 = (double)(y3 - cy) / hei;
    double dy4 = (double)(y4 - cy) / hei;
    // Match cairo: arc(arc2, arc1) CCW, arc2=atan2(y4,x4), arc1=atan2(y3,x3)
    double arc_start = atan2(dy4, dx4);
    double arc_end   = atan2(dy3, dx3);

    // Build arc path in user coordinates (path survives save/restore)
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, cx, cy);
    CGContextScaleCTM(ctx, wid, hei);
    CGContextMoveToPoint(ctx, 0.5 * cos(arc_start), 0.5 * sin(arc_start));
    CGContextAddArc(ctx, 0, 0, 0.5, arc_start, arc_end, false); // false = CCW
    CGContextRestoreGState(ctx);

    // If recording path, we're done
    if (hdc->pathRecording)
    {
        return TRUE;
    }
    CGContextSaveGState(ctx);
    DrawPathStroke(ctx, hdc, wid, hei, x1, y1);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL Chord(HDC hdc, int x1, int y1, int x2, int y2, int x3, int y3, int x4, int y4)
{
    double wid = x2 - x1;
    double hei = y2 - y1;
    if (wid == 0 || hei == 0)
        return FALSE;
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    double cx = (x1 + x2) / 2.0;
    double cy = (y1 + y2) / 2.0;
    double dx3 = (double)(x3 - cx) / wid;
    double dx4 = (double)(x4 - cx) / wid;
    double dy3 = (double)(y3 - cy) / hei;
    double dy4 = (double)(y4 - cy) / hei;
    // Match cairo: arc(arc2, arc1) CCW
    double arc_start = atan2(dy4, dx4);
    double arc_end   = atan2(dy3, dx3);

    // Build chord path in user coordinates (path survives save/restore)
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, cx, cy);
    CGContextScaleCTM(ctx, wid, hei);
    CGContextMoveToPoint(ctx, 0.5 * cos(arc_start), 0.5 * sin(arc_start));
    CGContextAddArc(ctx, 0, 0, 0.5, arc_start, arc_end, false); // false = CCW
    CGContextClosePath(ctx);
    CGContextRestoreGState(ctx);

    // If recording path, we're done
    if (hdc->pathRecording)
    {
        return TRUE;
    }
    CGContextSaveGState(ctx);
    DrawPathStroke(ctx, hdc, wid, hei, x1, y1);
    CGContextRestoreGState(ctx);
    return TRUE;
}


static inline CGAffineTransform calc_total(HDC hdc)
{
    CGAffineTransform total = *hdc->worldMtx;
    total.tx += (CGFloat)hdc->ptOrigin.x;
    total.ty += (CGFloat)hdc->ptOrigin.y;
    return total;
}

// Apply the delta from oldTotal to the current hdc total to the CG context.
// CoreGraphics has no CGContextSetCTM (absolute set); only CGContextConcatCTM
// (multiply).  So we compute delta = inv(oldTotal) * newTotal and concat that.
// The caller must pass the total computed *before* it mutated hdc members.
static void update_transform(HDC hdc, CGAffineTransform oldTotal)
{
    if(!hdc->cgCtx) return;
    CGContextRef ctx = hdc->cgCtx;
    CGAffineTransform newTotal = calc_total(hdc);
    CGAffineTransform delta = CGAffineTransformConcat(newTotal, CGAffineTransformInvert(oldTotal));
    CGContextConcatCTM(ctx, delta);
}

BOOL SetViewportOrgEx(HDC hdc, int x, int y, LPPOINT lppt)
{
    if (lppt)
    {
        lppt->x = hdc->ptOrigin.x;
        lppt->y = hdc->ptOrigin.y;
    }
    int dx = x - hdc->ptOrigin.x;
    int dy = y - hdc->ptOrigin.y;
    CGAffineTransform oldTotal = calc_total(hdc);
    hdc->ptOrigin.x = x;
    hdc->ptOrigin.y = y;
    update_transform(hdc, oldTotal);
    /* CG bbox 在新视口下自动平移 (-dx,-dy)（同一设备裁剪区的逻辑重表达），
     * 记账 region 必须同步平移，否则 GetClipRgn 与 CG 真裁剪脱节。 */
    appleClipOffset(hdc, -dx, -dy);
    return TRUE;
}

BOOL GetViewportOrgEx(HDC hdc, LPPOINT lpPoint)
{
    if (!lpPoint)
        return FALSE;
    lpPoint->x = hdc->ptOrigin.x;
    lpPoint->y = hdc->ptOrigin.y;
    return TRUE;
}

BOOL OffsetViewportOrgEx(HDC hdc, int x, int y, LPPOINT lppt)
{
    x += hdc->ptOrigin.x;
    y += hdc->ptOrigin.y;
    return SetViewportOrgEx(hdc, x, y, lppt);
}

BOOL WINAPI SetWindowOrgEx(HDC hdc,        // handle to device context
                           int X,          // new x-coordinate of window origin
                           int Y,          // new y-coordinate of window origin
                           LPPOINT lpPoint // original window origin
)
{
    // todo:hjx
    return SetViewportOrgEx(hdc, X, Y, lpPoint);
}

BOOL WINAPI SetWindowExtEx(HDC hdc,      // handle to device context
                           int nXExtent, // new horizontal window extent
                           int nYExtent, // new vertical window extent
                           LPSIZE lpSize // original window extent
)
{
    // todo:hjx
    return FALSE;
}

BOOL GetWorldTransform(HDC hdc, LPXFORM lpxf)
{
    lpxf->eM11 = hdc->worldMtx->a;
    lpxf->eM12 = hdc->worldMtx->b;
    lpxf->eM21 = hdc->worldMtx->c;
    lpxf->eM22 = hdc->worldMtx->d;
    lpxf->eDx = hdc->worldMtx->tx;
    lpxf->eDy = hdc->worldMtx->ty;
    return TRUE;
}

BOOL SetWorldTransform(HDC hdc, const XFORM *lpxf)
{
    if (!lpxf)
        return FALSE;
    CGAffineTransform mtx = CGAffineTransformMake(lpxf->eM11, lpxf->eM12, lpxf->eM21, lpxf->eM22, lpxf->eDx, lpxf->eDy);
    // 与 cairo 后端一致：拒绝不可逆/非有限矩阵。写入奇异 CTM 后
    // CGAffineTransformInvert 也无法把它还原，整块绘制区域会一直退化为 0。
    if (!CGAffineTransformIsInvertible(mtx))
        return FALSE;
    CGAffineTransform oldTotal = calc_total(hdc);
    *hdc->worldMtx = mtx;
    update_transform(hdc, oldTotal);
    return TRUE;
}

BOOL ModifyWorldTransform(HDC hdc,              // handle to device context
                          const XFORM *lpXform, // transformation data
                          DWORD iMode           // modification mode
)
{
    CGAffineTransform oldTotal = calc_total(hdc);
    // Win32 语义：MWT_IDENTITY 时忽略 lpXform，允许传 NULL（cairo 的
    // _win32_scaled_font_set_identity_transform 就是这么调用的）。
    if (iMode == MWT_IDENTITY)
    {
        *hdc->worldMtx = CGAffineTransformIdentity;
        update_transform(hdc, oldTotal);
        return TRUE;
    }
    // 其余模式必须给出变换矩阵。
    if (!lpXform)
        return FALSE;
    CGAffineTransform mtx = CGAffineTransformMake(lpXform->eM11, lpXform->eM12, lpXform->eM21, lpXform->eM22, lpXform->eDx, lpXform->eDy);
    if (!CGAffineTransformIsInvertible(mtx))
        return FALSE;
    CGAffineTransform result;
    switch (iMode)
    {
    case MWT_LEFTMULTIPLY:
        result = CGAffineTransformConcat(mtx, *hdc->worldMtx);
        break;
    case MWT_RIGHTMULTIPLY:
        result = CGAffineTransformConcat(*hdc->worldMtx, mtx);
        break;
    default:
        return FALSE;
    }
    if (!CGAffineTransformIsInvertible(result))
        return FALSE;
    *hdc->worldMtx = result;
    update_transform(hdc, oldTotal);
    return TRUE;
}

int SetROP2(HDC hdc, int rop2)
{
    int ret = hdc->rop2;
    hdc->rop2 = rop2;
    return ret;
}

COLORREF SetTextColor(HDC hdc, COLORREF color)
{
    COLORREF ret = hdc->crText;
    hdc->crText = color;
    return ret;
}

COLORREF GetTextColor(HDC hdc)
{
    return hdc->crText;
}

BOOL SetBrushOrgEx(HDC hdc, int x, int y, LPPOINT lppt)
{
    if (!hdc)
        return FALSE;
    if (lppt)
        *lppt = hdc->brushOrg;
    hdc->brushOrg.x = x;
    hdc->brushOrg.y = y;
    return TRUE;
}

BOOL GetBrushOrgEx(HDC hdc, LPPOINT lppt)
{
    if (!hdc || !lppt)
        return FALSE;
    *lppt = hdc->brushOrg;
    return TRUE;
}

HBITMAP CreateBitmap(int nWidth,         // bitmap width, in pixels
                     int nHeight,        // bitmap height, in pixels
                     UINT cPlanes,       // number of color planes
                     UINT cBitsPerPel,   // number of bits to identify color
                     CONST VOID *lpvBits // color data array
)
{
    if (cPlanes != 1)
        return nullptr;
    GdiBitmap *ret = nullptr;
    switch (cBitsPerPel)
    {
    case 1: // mono color
        ret = GdiBitmapCreate(nWidth, nHeight, GDI_BMP_A1);
        if (!ret)
            break;
        if (lpvBits)
        {
            memcpy(ret->data, lpvBits, ret->stride * nHeight);
        }
        break;
    case 32:
        ret = GdiBitmapCreate(nWidth, nHeight, GDI_BMP_ARGB32);
        if (!ret)
            break;
        if (lpvBits)
        {
            memcpy(ret->data, lpvBits, ret->stride * nHeight);
        }
        break;
    }
    if (ret)
    {
        return (HBITMAP)InitGdiObj(OBJ_BITMAP, ret);
    }
    else
    {
        return nullptr;
    }
}

static double color16_to_double(USHORT v)
{
    return v * 1.0 / 0xffff;
}

static void NormalizeRect(RECT *prc)
{
    if (prc->left > prc->right)
    {
        std::swap(prc->left, prc->right);
    }
    if (prc->top > prc->bottom)
    {
        std::swap(prc->top, prc->bottom);
    }
}

BOOL GradientFill(HDC hdc, TRIVERTEX *pVertices, ULONG nVertices, void *pMesh, ULONG nMeshElements, DWORD dwMode)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (dwMode == GRADIENT_FILL_TRIANGLE) {
        for (ULONG i = 0; i < nMeshElements; i++) {
            PGRADIENT_TRIANGLE tri = &((PGRADIENT_TRIANGLE)pMesh)[i];
            if (tri->Vertex1 >= nVertices || tri->Vertex2 >= nVertices || tri->Vertex3 >= nVertices)
                return FALSE;
            TRIVERTEX *v0 = pVertices + tri->Vertex1;
            TRIVERTEX *v1 = pVertices + tri->Vertex2;
            TRIVERTEX *v2 = pVertices + tri->Vertex3;
            double r = (color16_to_double(v0->Red) + color16_to_double(v1->Red) + color16_to_double(v2->Red)) / 3.0;
            double g = (color16_to_double(v0->Green) + color16_to_double(v1->Green) + color16_to_double(v2->Green)) / 3.0;
            double b = (color16_to_double(v0->Blue) + color16_to_double(v1->Blue) + color16_to_double(v2->Blue)) / 3.0;
            double a = (color16_to_double(v0->Alpha) + color16_to_double(v1->Alpha) + color16_to_double(v2->Alpha)) / 3.0;
            CGContextSetRGBFillColor(ctx, r, g, b, a);
            CGContextMoveToPoint(ctx, v0->x, v0->y);
            CGContextAddLineToPoint(ctx, v1->x, v1->y);
            CGContextAddLineToPoint(ctx, v2->x, v2->y);
            CGContextClosePath(ctx);
            CGContextFillPath(ctx);
        }
        return TRUE;
    }
    PGRADIENT_RECT pGradientRect = (PGRADIENT_RECT)pMesh;
    for (ULONG i = 0; i < nMeshElements; i++)
    {
        if (pGradientRect[i].UpperLeft >= nVertices || pGradientRect[i].LowerRight >= nVertices)
            return FALSE;
        TRIVERTEX *vertix0 = pVertices + pGradientRect[i].UpperLeft;
        TRIVERTEX *vertix1 = pVertices + pGradientRect[i].LowerRight;
        CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
        CGFloat colors[8] = {
            color16_to_double(vertix0->Red), color16_to_double(vertix0->Green),
            color16_to_double(vertix0->Blue), color16_to_double(vertix0->Alpha),
            color16_to_double(vertix1->Red), color16_to_double(vertix1->Green),
            color16_to_double(vertix1->Blue), color16_to_double(vertix1->Alpha)
        };
        CGGradientRef gradient = CGGradientCreateWithColorComponents(colorSpace, colors, NULL, 2);
        CGColorSpaceRelease(colorSpace);
        RECT rc = { vertix0->x, vertix0->y, vertix1->x, vertix1->y };
        NormalizeRect(&rc);
        CGContextSaveGState(ctx);
        CGContextClipToRect(ctx, CGRectMake(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top));
        CGPoint start, end;
        if (dwMode == GRADIENT_FILL_RECT_H) {
            start = CGPointMake(vertix0->x, vertix0->y);
            end = CGPointMake(vertix1->x, vertix0->y);
        } else {
            start = CGPointMake(vertix0->x, vertix0->y);
            end = CGPointMake(vertix0->x, vertix1->y);
        }
        CGContextDrawLinearGradient(ctx, gradient, start, end, 0);
        CGGradientRelease(gradient);
        CGContextRestoreGState(ctx);
    }
    return TRUE;
}

int GetDeviceCaps(HDC hdc, int cap)
{
    switch (cap)
    {
    case BITSPIXEL:
        return 32; // todo:hjx
    case PLANES:
        return 1;
    case LOGPIXELSX:
        return GetSystemScale() * 96 / 100;
    case LOGPIXELSY:
        return GetSystemScale() * 96 / 100;
    case TECHNOLOGY:
        return DT_RASDISPLAY; // todo:hjx
    }

    return 0;
}

void SetCursorID(HICON hIcon, WORD cursorId)
{
    hIcon->cursorId = cursorId;
}

WORD GetCursorID(HICON hIcon)
{
    return hIcon->cursorId;
}

POINT GetIconHotSpot(HICON hIcon)
{
    POINT ret = { (LONG)hIcon->xHotspot, (LONG)hIcon->yHotspot };
    return ret;
}

BOOL GetIconInfo(HICON hIcon, PICONINFO piconinfo)
{
    if (!hIcon)
        return FALSE;
    piconinfo->fIcon = hIcon->fIcon;
    piconinfo->xHotspot = hIcon->xHotspot;
    piconinfo->yHotspot = hIcon->yHotspot;
    if (hIcon->hbmColor)
    {
        BITMAP bm;
        GetObject(hIcon->hbmColor, sizeof(bm), &bm);
        piconinfo->hbmColor = CreateBitmap(bm.bmWidth, bm.bmHeight, bm.bmPlanes, bm.bmBitsPixel, bm.bmBits);
    }
    else
    {
        piconinfo->hbmColor = nullptr;
    }
    if (hIcon->hbmMask)
    {
        BITMAP bm;
        GetObject(hIcon->hbmMask, sizeof(bm), &bm);
        piconinfo->hbmMask = CreateBitmap(bm.bmWidth, bm.bmHeight, bm.bmPlanes, bm.bmBitsPixel, bm.bmBits);
    }
    else
    {
        piconinfo->hbmMask = nullptr;
    }
    return TRUE;
}

HICON CreateIconIndirect(PICONINFO piconinfo)
{
    HICON__ *icon = new HICON__();
    icon->fIcon = piconinfo->fIcon;
    icon->hbmColor = (HBITMAP)RefGdiObj(piconinfo->hbmColor);
    icon->hbmMask = (HBITMAP)RefGdiObj(piconinfo->hbmMask);
    /* real Windows ignores the requested hotspot for icons (fIcon=TRUE)
       and forces it to the bitmap centre; only cursors keep the caller's
       hotspot (verified on real Windows: an 8x8 icon always reports 4,4) */
    if (piconinfo->fIcon)
    {
        BITMAP bm = {};
        if (icon->hbmColor && GetObject(icon->hbmColor, sizeof(bm), &bm))
        {
            icon->xHotspot = bm.bmWidth / 2;
            icon->yHotspot = bm.bmHeight / 2;
        }
        else if (icon->hbmMask && GetObject(icon->hbmMask, sizeof(bm), &bm))
        {
            icon->xHotspot = bm.bmWidth / 2;
            icon->yHotspot = (bm.bmHeight / 2) / 2;
        }
        else
        {
            icon->xHotspot = piconinfo->xHotspot;
            icon->yHotspot = piconinfo->yHotspot;
        }
    }
    else
    {
        icon->xHotspot = piconinfo->xHotspot;
        icon->yHotspot = piconinfo->yHotspot;
    }
    return icon;
}

BOOL DrawIcon(HDC hDC, int X, int Y, HICON hIcon)
{
    return DrawIconEx(hDC, X, Y, hIcon, -1, -1, 0, NULL, DI_NORMAL);
}

BOOL DrawIconEx(HDC hDC, int xLeft, int yTop, HICON hIcon, int cxWidth, int cyWidth, UINT istepIfAniCur, HBRUSH hbrFlickerFreeDraw, UINT diFlags)
{
    if (!hIcon || !hIcon->hbmColor)
        return FALSE;
    BITMAP bm;
    GetObject(hIcon->hbmColor, sizeof(bm), &bm);
    if (bm.bmBitsPixel != 32)
        return FALSE;
    if (cxWidth < 0)
        cxWidth = bm.bmWidth;
    if (cyWidth < 0)
        cyWidth = bm.bmHeight;

    if(!hDC->cgCtx) return FALSE;
    CGContextRef ctx = hDC->cgCtx;
    GdiBitmap *surf = (GdiBitmap *)GetGdiObjPtr(hIcon->hbmColor);
    if (!surf) return FALSE;
    CGImageRef imageRef = surf->getImage();
    if (!imageRef) return FALSE;
    CGContextSaveGState(ctx);
    CGRect destRect = CGRectMake(xLeft, yTop, cxWidth, cyWidth);
    CGRect srcRect = CGRectMake(0,0, cxWidth,cyWidth);
    drawImage(ctx, destRect, imageRef,srcRect);
    CGContextRestoreGState(ctx);
    CGImageRelease(imageRef);
    return TRUE;
}

BOOL DestroyIcon(HICON hIcon)
{
    if (!hIcon)
        return FALSE;
    // Windows 语义：LoadCursor() 返回的是系统共享光标，DestroyIcon / DestroyCursor
    // 对它必须失败并保持句柄有效。swinx 的标准光标由 CursorMgr 缓存复用，若在这里
    // 真的销毁，缓存里就留下悬空句柄：下一次 LoadCursor() 会把它原样返回，随后
    // GetIconInfo()/GetObject() 解引用已释放对象而崩溃。
    if (CursorMgr::isStdCursor((HCURSOR)hIcon))
        return FALSE;
    if (hIcon->hbmColor)
        DeleteObject(hIcon->hbmColor);
    if (hIcon->hbmMask)
        DeleteObject(hIcon->hbmMask);
    delete hIcon;
    return TRUE;
}

BOOL WINAPI GetTextMetricsA(HDC hdc, TEXTMETRICA *txtMetric)
{
    assert(txtMetric);
    if (!hdc)
    {
        assert(hdc);
    }
    if (!ApplyFont(hdc))
        return FALSE;
    memset(txtMetric, 0, sizeof(TEXTMETRICA));
    LOGFONTA *lf = (LOGFONTA *)GetGdiObjPtr(hdc->hfont);
    if (!lf) return FALSE;
    const char *fontName = lf->lfFaceName;
    CFStringRef cfFontName = CFStringCreateWithCString(NULL, fontName, kCFStringEncodingUTF8);
    CGFloat fontSize = abs(lf->lfHeight) > 0 ? abs(lf->lfHeight) : 12.0;
    CTFontRef ctFont = CTFontCreateWithName(cfFontName, fontSize, NULL);
    CFRelease(cfFontName);
    if (!ctFont) return FALSE;
    CGFloat ascent = CTFontGetAscent(ctFont);
    CGFloat descent = CTFontGetDescent(ctFont);
    CGFloat leading = CTFontGetLeading(ctFont);
    txtMetric->tmAscent = (LONG)ceil(ascent);
    txtMetric->tmDescent = (LONG)ceil(descent);
    txtMetric->tmHeight = (LONG)ceil(ascent + descent + leading);
    unichar xChar = 'x';
    CFStringRef xStr = CFStringCreateWithCharacters(NULL, &xChar, 1);
    CFStringRef keys[] = { kCTFontAttributeName };
    CFTypeRef values[] = { ctFont };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, (const void **)keys, (const void **)values, 1, NULL, NULL);
    CFAttributedStringRef attrStr = CFAttributedStringCreate(NULL, xStr, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(attrStr);
    double w = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    txtMetric->tmAveCharWidth = (LONG)ceil(w);
    txtMetric->tmExternalLeading = (LONG)leading;
    CFRelease(line);
    CFRelease(attrStr);
    CFRelease(attrs);
    CFRelease(xStr);
    // TMPF_FIXED_PITCH（bit 0）在真实 GDI 里是反着用的：比例字体返回 1，等宽字体
    // 返回 0。WebKit 的 SimpleFontData::determinePitch() 就照这个语义写成
    // m_treatAsFixedPitch = !(tmPitchAndFamily & TMPF_FIXED_PITCH)，这里如果留 0，
    // 所有字体都会被判成等宽，RenderText::widthFromCache 于是拿空格宽度度量整段
    // ASCII，行宽塌缩成 len * spaceWidth（每个字形占同一个宽度）。
    // 探测只看 advance 是否全等，与字号、单位无关；用上面那个 ctFont，保证和
    // CoreText 实际渲染时用的是同一个字体。
    BYTE fixedPitchBit = TMPF_FIXED_PITCH;
    {
        static const unichar probe[] = { 'i', 'I', 'l', '1', 'M', 'W', '0', 'm', '@' };
        CGGlyph probeGlyphs[9];
        CGSize probeAdvances[9];
        if (CTFontGetGlyphsForCharacters(ctFont, probe, probeGlyphs, 9))
        {
            CTFontGetAdvancesForGlyphs(ctFont, kCTFontOrientationHorizontal, probeGlyphs, probeAdvances, (CFIndex)9);
            // 用 min/max 容差比较，避免浮点噪声把真正的等宽字体判成比例字体。
            CGFloat minAdvance = probeAdvances[0].width;
            CGFloat maxAdvance = probeAdvances[0].width;
            bool allMapped = true;
            for (int i = 0; i < 9; i++)
            {
                if (!probeGlyphs[i])
                    allMapped = false;
                if (probeAdvances[i].width < minAdvance)
                    minAdvance = probeAdvances[i].width;
                if (probeAdvances[i].width > maxAdvance)
                    maxAdvance = probeAdvances[i].width;
            }
            fixedPitchBit = (allMapped && maxAdvance - minAdvance < 0.01) ? 0 : TMPF_FIXED_PITCH;
        }
    }
    CFRelease(ctFont);
    txtMetric->tmDigitizedAspectX = 100;
    txtMetric->tmDigitizedAspectY = 100;
    txtMetric->tmItalic = lf->lfItalic;
    txtMetric->tmUnderlined = lf->lfUnderline;
    txtMetric->tmStruckOut = lf->lfStrikeOut;
    txtMetric->tmCharSet = lf->lfCharSet;
    // GDI 语义：高 4 位是 family，低 4 位是 TMPF_* 标志。swinx 解析出来的都是
    // TrueType/OpenType 轮廓字体，必须报告 TMPF_VECTOR|TMPF_TRUETYPE；否则 cairo
    // 的 win32 字体后端会把字体判定为位图字体（is_bitmap），改用
    // GetCharWidth32(字形索引) 估算字形包围盒，字形会被裁成 1 像素宽。
    txtMetric->tmPitchAndFamily = (BYTE)((lf->lfPitchAndFamily & 0xF0) | TMPF_VECTOR | TMPF_TRUETYPE | fixedPitchBit);
    return TRUE;
}

BOOL WINAPI GetTextMetricsW(HDC hdc, TEXTMETRICW *txtMetric)
{
    TEXTMETRICA metricA;
    if (!GetTextMetricsA(hdc, &metricA))
        return FALSE;
    memset(txtMetric, 0, sizeof(TEXTMETRICW));
    txtMetric->tmAscent = metricA.tmAscent;
    txtMetric->tmDescent = metricA.tmDescent;
    txtMetric->tmHeight = metricA.tmHeight;
    txtMetric->tmAveCharWidth = metricA.tmAveCharWidth;
    txtMetric->tmExternalLeading = metricA.tmExternalLeading; // todo:hjx
    txtMetric->tmDigitizedAspectX = metricA.tmDigitizedAspectX;
    txtMetric->tmDigitizedAspectY = metricA.tmDigitizedAspectY;

    txtMetric->tmItalic = metricA.tmItalic;
    txtMetric->tmUnderlined = metricA.tmUnderlined;
    txtMetric->tmStruckOut = metricA.tmStruckOut;
    txtMetric->tmCharSet = metricA.tmCharSet;
    txtMetric->tmPitchAndFamily = metricA.tmPitchAndFamily;
    txtMetric->tmOverhang = metricA.tmOverhang;

    return TRUE;
}

// Real Win32 GetTextFace semantics (probed on Windows): with a NULL buffer it
// returns the required size *including* the NUL; with a buffer it copies at
// most nCount-1 characters plus the NUL and returns the number of characters
// copied *excluding* the NUL (truncation instead of failure).
int GetTextFaceA(HDC hdc, int nCount, LPSTR lpFaceName)
{
    assert(hdc->hfont);
    LOGFONTA *lf = (LOGFONTA *)GetGdiObjPtr(hdc->hfont);
    int len = strlen(lf->lfFaceName);
    if (!lpFaceName)
        return len + 1;
    if (nCount <= 0)
        return 0;
    int copy = len < nCount - 1 ? len : nCount - 1;
    memcpy(lpFaceName, lf->lfFaceName, copy);
    lpFaceName[copy] = '\0';
    return copy;
}

int GetTextFaceW(HDC hdc, int nCount, LPWSTR lpFaceName)
{
    assert(hdc->hfont);
    LOGFONTA *lf = (LOGFONTA *)GetGdiObjPtr(hdc->hfont);
    wchar_t face[LF_FACESIZE];
    int len = MultiByteToWideChar(CP_UTF8, 0, lf->lfFaceName, -1, face, LF_FACESIZE);
    if (len <= 0)
        return 0;
    len -= 1; // exclude the NUL
    if (!lpFaceName)
        return len + 1;
    if (nCount <= 0)
        return 0;
    int copy = len < nCount - 1 ? len : nCount - 1;
    memcpy(lpFaceName, face, copy * sizeof(wchar_t));
    lpFaceName[copy] = 0;
    return copy;
}

BOOL Polygon_Priv(HDC hdc, const POINT *apt, int cpt)
{
    if (!hdc || !hdc->cgCtx || cpt < 2)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (hdc->pathRecording)
    {
        CGContextMoveToPoint(ctx, apt[0].x, apt[0].y);
        for (int i = 1; i < cpt; i++)
        {
            CGContextAddLineToPoint(ctx, apt[i].x, apt[i].y);
        }
        CGContextClosePath(ctx);
        return TRUE;
    }
    CGContextMoveToPoint(ctx, apt[0].x, apt[0].y);
    for (int i = 1; i < cpt; i++)
    {
        CGContextAddLineToPoint(ctx, apt[i].x, apt[i].y);
    }
    CGContextClosePath(ctx);
    CGContextSaveGState(ctx);
    CGRect bb = CGContextGetPathBoundingBox(ctx);
    DrawPathFillStroke(ctx, hdc,  bb.size.width, bb.size.height, bb.origin.x, bb.origin.y);
    CGContextRestoreGState(ctx);
    return TRUE;
}

UINT WINAPI SetTextAlign(HDC hdc, UINT align)
{
    UINT ret = hdc->textAlign;
    hdc->textAlign = align;
    return ret;
}

UINT WINAPI GetTextAlign(HDC hdc)
{
    return hdc->textAlign;
}

COLORREF WINAPI GetNearestColor(HDC hdc,         // handle to DC
                                COLORREF crColor // color to be matched
)
{
    return crColor;
}

BOOL WINAPI ExtTextOutA(HDC hdc,          // handle to DC
                        int X,            // x-coordinate of reference point
                        int Y,            // y-coordinate of reference point
                        UINT fuOptions,   // text-output options
                        CONST RECT *lprc, // optional dimensions
                        LPCSTR lpString,  // string
                        UINT cbCount,     // number of characters in string
                        CONST INT *lpDx   // array of spacing values
)
{
    if(!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    if (cbCount < 0)
        cbCount = (UINT)strlen(lpString);

    /* lpDx 非空：逐字符间距路径（Win32 语义：lpDx[i] 为第 i 个字符原点到第
     * i+1 个字符原点的距离）。与 cairo.gdi 的 ExtTextOutA 保持一致：
     *   - lpDx 按 UTF-8 字符索引（跨多字节字符时一个字符对应一个 lpDx 项）；
     *   - 总宽 = Σ lpDx[i]，TA_RIGHT/TA_CENTER 据此对齐；
     *   - 逐字符绘制，每画完一个字符 x += lpDx[i]。 */
    if (lpDx)
    {
        CGContextSaveGState(ctx);
        if (lprc && (fuOptions & ETO_CLIPPED))
            CGContextClipToRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
        if (lprc && (fuOptions & ETO_OPAQUE))
        {
            CairoColor cr(hdc->crBk);
            CGContextSetRGBFillColor(ctx, cr.r, cr.g, cr.b, cr.a);
            CGContextFillRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
        }

        // 按字符累加总宽，并统计字符数
        int cChars = 0;
        int wid = 0;
        {
            const char *p = lpString;
            int remaining = (int)cbCount;
            while (remaining > 0)
            {
                int chLen = swinx::UTF8CharLength(*p);
                if (chLen > remaining) chLen = remaining;
                wid += lpDx[cChars];
                p += chLen;
                remaining -= chLen;
                cChars++;
            }
        }

        // ascent/descent 用字体度量（对应 cairo 的 cairo_font_extents）
        CGFloat ascent = 0, descent = 0;
        CTFontRef ctFont = CreateCTFontFromDC(hdc);
        if (ctFont)
        {
            ascent = CTFontGetAscent(ctFont);
            descent = CTFontGetDescent(ctFont);
            CFRelease(ctFont);
        }

        double x = X, y = Y;
        // Win32: with TA_UPDATECP the x/y parameters are ignored and drawing
        // starts at the current position (see TextOutA).
        if (hdc->textAlign & TA_UPDATECP)
        {
            CGPoint cur = CGPointMake(0, 0);
            if (!CGContextIsPathEmpty(ctx))
                cur = CGContextGetPathCurrentPoint(ctx);
            x = (int)cur.x;
            y = (int)cur.y;
        }
        switch (hdc->textAlign & (TA_RIGHT | TA_CENTER))
        {
        case TA_RIGHT:
            x -= wid;
            break;
        case TA_CENTER:
            x -= wid / 2;
            break;
        }
        switch (hdc->textAlign & (TA_BASELINE | TA_BOTTOM | TA_TOP))
        {
        case TA_TOP:
            y += ascent;
            break;
        case TA_BASELINE:
            break;
        case TA_BOTTOM:
            y -= descent;
            break;
        }

        if (hdc->pathRecording)
        {
            // Path mode: 逐字符把字形轮廓加进 ctx path（与 AddGlyphsToCtxPath
            // 的绝对坐标一致，无需逐字符 move_to）
            CGPoint oldPt;
            bool hasOldPt = !CGContextIsPathEmpty(ctx);
            if (hasOldPt)
                oldPt = CGContextGetPathCurrentPoint(ctx);
            CGContextMoveToPoint(ctx, x, y);
            const char *p = lpString;
            int remaining = (int)cbCount;
            int i = 0;
            while (remaining > 0)
            {
                int chLen = swinx::UTF8CharLength(*p);
                if (chLen > remaining) chLen = remaining;
                CTLineRef chLine = CreateCTLineWithDC(hdc, p, chLen, NULL, NULL, NULL);
                if (chLine)
                {
                    AddGlyphsToCtxPath(hdc, chLine, x, y, 0);
                    CFRelease(chLine);
                }
                x += lpDx[i];
                p += chLen;
                remaining -= chLen;
                i++;
            }
            if (!(hdc->textAlign & TA_UPDATECP))
            {
                if (hasOldPt)
                    CGContextMoveToPoint(ctx, oldPt.x, oldPt.y);
                else
                    CGContextMoveToPoint(ctx, 0, 0);
            }
        }
        else
        {
            // Non-path mode: 逐字符设置 text matrix 并绘制
            const char *p = lpString;
            int remaining = (int)cbCount;
            int i = 0;
            while (remaining > 0)
            {
                int chLen = swinx::UTF8CharLength(*p);
                if (chLen > remaining) chLen = remaining;
                CTLineRef chLine = CreateCTLineWithDC(hdc, p, chLen, NULL, NULL, NULL);
                if (chLine)
                {
                    CGContextSetTextMatrix(ctx, CGAffineTransformMake(1, 0, 0, -1, x, y));
                    CTLineDraw(chLine, ctx);
                    CFRelease(chLine);
                }
                x += lpDx[i];
                p += chLen;
                remaining -= chLen;
                i++;
            }
            // TA_UPDATECP: advance the current position to the end of the text
            if (hdc->textAlign & TA_UPDATECP)
                CGContextMoveToPoint(ctx, x, y);
        }
        CGContextRestoreGState(ctx);
        return TRUE;
    }

    CGFloat ascent = 0, descent = 0, lineWid = 0;
    CTLineRef line = CreateCTLineWithDC(hdc, lpString, (int)cbCount, &ascent, &descent, &lineWid);
    double x = X, y = Y;
    // Win32: with TA_UPDATECP the x/y parameters are ignored and drawing
    // starts at the current position (see TextOutA).
    if (hdc->textAlign & TA_UPDATECP)
    {
        CGPoint cur = CGPointMake(0, 0);
        if (!CGContextIsPathEmpty(ctx))
            cur = CGContextGetPathCurrentPoint(ctx);
        x = (int)cur.x;
        y = (int)cur.y;
    }
    switch (hdc->textAlign & (TA_RIGHT | TA_CENTER))
    {
    case TA_RIGHT:
        x -= lineWid;
        break;
    case TA_CENTER:
        x -= lineWid / 2;
        break;
    }
    switch (hdc->textAlign & (TA_BASELINE | TA_BOTTOM | TA_TOP))
    {
    case TA_TOP:
        y += ascent;
        break;
    case TA_BASELINE:
        break;
    case TA_BOTTOM:
        y -= descent;
        break;
    }

    if (hdc->pathRecording)
    {
        CGPoint oldPt;
        bool hasOldPt = !CGContextIsPathEmpty(ctx);
        if (hasOldPt)
            oldPt = CGContextGetPathCurrentPoint(ctx);
        CGContextMoveToPoint(ctx, x, y);
        if (line)
            AddGlyphsToCtxPath(hdc, line, x, y, lineWid);
        // Restore the current point unless TA_UPDATECP (Win32 semantics:
        // text output only updates the current position under TA_UPDATECP).
        // Note: TA_NOUPDATECP == 0, so testing it directly is always false.
        if (!(hdc->textAlign & TA_UPDATECP))
        {
            if (hasOldPt)
                CGContextMoveToPoint(ctx, oldPt.x, oldPt.y);
            else
                CGContextMoveToPoint(ctx, 0, 0);
        }
    }
    else
    {
        // Non-path mode: wrap everything in save/restore so ctx state (text
        // matrix, fill color, clip, path) is fully restored on exit — matches
        // 47bed2e and cairo's cairo_save/cairo_restore around cairo_show_text.
        // OPAQUE fill uses an inner save/restore to isolate the fill color.
        // Do NOT call CGContextMoveToPoint after restore — it pollutes the
        // ctx path and breaks subsequent drawing (e.g. Scintilla).
        CGContextSaveGState(ctx);
        if (lprc && (fuOptions & ETO_CLIPPED))
            CGContextClipToRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
        if (lprc && (fuOptions & ETO_OPAQUE))
        {
            CairoColor cr(hdc->crBk);
            CGContextSetRGBFillColor(ctx, cr.r, cr.g, cr.b, cr.a);
            CGContextFillRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
        }
        CGContextSetTextMatrix(ctx, CGAffineTransformMake(1, 0, 0, -1, x, y));
        if (line)
            CTLineDraw(line, ctx);
        CGContextRestoreGState(ctx);
        // TA_UPDATECP: advance the current position to the end of the text
        // (without it the save/restore above leaves the current point alone).
        if (hdc->textAlign & TA_UPDATECP)
            CGContextMoveToPoint(ctx, x + lineWid, y);
    }
    if (line)
        CFRelease(line);
    return TRUE;
}

// ETO_GLYPH_INDEX: lpString 里存的是字形索引（WORD），不是字符码点。
// cairo 的 win32 字形光栅化（cairo-win32-font.c 的 _draw_glyphs_on_surface）
// 依赖这个语义把字形画进 DIB；CTLine 只能由字符串生成字形，所以这里用
// CTFontDrawGlyphs 直接按索引绘制。
static BOOL ExtTextOutGlyphIndices(HDC hdc, int X, int Y, UINT fuOptions, const RECT *lprc,
                                   const WORD *glyphs, UINT count, const INT *lpDx)
{
    CGContextRef ctx = hdc->cgCtx;
    if (!ctx)
        return FALSE;
    if (count == 0)
        return TRUE;

    CTFontRef ctFont = CreateCTFontFromDC(hdc);
    if (!ctFont)
        return FALSE;

    std::vector<CGSize> advances(count);
    CTFontGetAdvancesForGlyphs(ctFont, kCTFontOrientationHorizontal, glyphs, &advances[0], (CFIndex)count);

    // Win32: lpDx[i] 是第 i 个字形原点到第 i+1 个字形原点的距离（lpDx 为空时
    // 用字体自身的步进）。总宽用于 TA_RIGHT/TA_CENTER 对齐。
    double wid = 0;
    for (UINT i = 0; i < count; ++i)
        wid += lpDx ? lpDx[i] : advances[i].width;

    double x = X, y = Y;
    if (hdc->textAlign & TA_UPDATECP)
    {
        CGPoint cur = CGPointMake(0, 0);
        if (!CGContextIsPathEmpty(ctx))
            cur = CGContextGetPathCurrentPoint(ctx);
        x = (int)cur.x;
        y = (int)cur.y;
    }
    switch (hdc->textAlign & (TA_RIGHT | TA_CENTER))
    {
    case TA_RIGHT:
        x -= wid;
        break;
    case TA_CENTER:
        x -= wid / 2;
        break;
    }
    switch (hdc->textAlign & (TA_BASELINE | TA_BOTTOM | TA_TOP))
    {
    case TA_TOP:
        y += CTFontGetAscent(ctFont);
        break;
    case TA_BOTTOM:
        y -= CTFontGetDescent(ctFont);
        break;
    }

    // 把所有字形轮廓合成到一条 y-down 的 user space 路径里。CoreText 的字形
    // 轮廓是 y-up，而 DC 的 user space 是 y-down（SelectObject(OBJ_BITMAP) 翻转
    // 了 CG CTM），所以变换里 d=-1 把 y 镜像回基线位置。
    //
    // 注意：不能用 CTFontDrawGlyphs —— 它的 position 属于 text space，会被
    // text matrix 一并变换，与这里的绝对 user space 坐标语义冲突（位置会被
    // 翻转到画布外）。AddGlyphsToCtxPath 用的也是这种「路径 + 变换」约定。
    CGMutablePathRef penPath = CGPathCreateMutable();
    {
        double penX = x;
        for (UINT i = 0; i < count; ++i)
        {
            CGAffineTransform t = CGAffineTransformMake(1, 0, 0, -1, penX, y);
            CGPathRef glyphPath = CTFontCreatePathForGlyph(ctFont, glyphs[i], &t);
            if (glyphPath)
            {
                CGPathAddPath(penPath, NULL, glyphPath);
                CGPathRelease(glyphPath);
            }
            penX += lpDx ? lpDx[i] : advances[i].width;
        }
    }

    if (hdc->pathRecording)
    {
        CGPoint oldPt;
        bool hasOldPt = !CGContextIsPathEmpty(ctx);
        if (hasOldPt)
            oldPt = CGContextGetPathCurrentPoint(ctx);
        CGContextAddPath(ctx, penPath);
        if (!(hdc->textAlign & TA_UPDATECP))
        {
            if (hasOldPt)
                CGContextMoveToPoint(ctx, oldPt.x, oldPt.y);
            else
                CGContextMoveToPoint(ctx, 0, 0);
        }
    }
    else
    {
        CGContextSaveGState(ctx);
        if (lprc && (fuOptions & ETO_CLIPPED))
            CGContextClipToRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
        if (lprc && (fuOptions & ETO_OPAQUE))
        {
            CairoColor crBk(hdc->crBk);
            CGContextSetRGBFillColor(ctx, crBk.r, crBk.g, crBk.b, crBk.a);
            CGContextFillRect(ctx, CGRectMake(lprc->left, lprc->top, lprc->right - lprc->left, lprc->bottom - lprc->top));
        }
        CairoColor crText(hdc->crText);
        CGContextSetRGBFillColor(ctx, crText.r, crText.g, crText.b, crText.a);
        CGContextAddPath(ctx, penPath);
        CGContextFillPath(ctx);
        CGContextRestoreGState(ctx);
        if (hdc->textAlign & TA_UPDATECP)
            CGContextMoveToPoint(ctx, x + wid, y);
    }
    CGPathRelease(penPath);
    CFRelease(ctFont);
    return TRUE;
}

BOOL WINAPI ExtTextOutW(HDC hdc,          // handle to DC
                        int X,            // x-coordinate of reference point
                        int Y,            // y-coordinate of reference point
                        UINT fuOptions,   // text-output options
                        CONST RECT *lprc, // optional dimensions
                        LPCWSTR lpString, // string
                        UINT cbCount,     // number of characters in string
                        CONST INT *lpDx   // array of spacing values
)
{
    if (fuOptions & ETO_GLYPH_INDEX)
        return ExtTextOutGlyphIndices(hdc, X, Y, fuOptions, lprc, (const WORD *)lpString, cbCount, lpDx);
    std::string str;
    tostring(lpString, cbCount, str);
    return ExtTextOutA(hdc, X, Y, fuOptions, lprc, str.c_str(), str.length(), lpDx);
}

Antialias WINAPI GetAntialiasMode(HDC hdc)
{
    if(!hdc->cgCtx) return (Antialias)0;
    return Antialias::ANTIALIAS_DEFAULT;
}

Antialias WINAPI SetAntialiasMode(HDC hdc, Antialias mode)
{
    if(!hdc->cgCtx) return (Antialias)0;
    Antialias ret = Antialias::ANTIALIAS_DEFAULT;
    if (mode == Antialias::ANTIALIAS_NONE) {
        CGContextSetShouldAntialias(hdc->cgCtx, false);
        CGContextSetAllowsAntialiasing(hdc->cgCtx, false);
    } else {
        CGContextSetShouldAntialias(hdc->cgCtx, true);
        CGContextSetAllowsAntialiasing(hdc->cgCtx, true);
    }
    return ret;
}

static unsigned char *getPixelData(HDC hdc, int x, int y)
{
    if (!hdc->bmp)
        return nullptr;
    CGPoint pt = CGPointMake(x, y);
    pt = CGPointApplyAffineTransform(pt, *hdc->worldMtx);
    pt.x += hdc->ptOrigin.x;
    pt.y += hdc->ptOrigin.y;
    GdiBitmap *surface = (GdiBitmap *)GetGdiObjPtr(hdc->bmp);
    int fmt = surface->format;
    if (fmt != GDI_BMP_ARGB32)
        return nullptr;
    int wid = surface->width;
    int hei = surface->height;
    if (pt.x < 0 || pt.y < 0 || pt.x >= wid || pt.y >= hei)
        return nullptr;
    unsigned char *data = surface->data;
    // Use the bitmap stride (CreateDIBSectionEx allows stride != width*4).
    int offset = (int)pt.y * surface->stride + (int)pt.x * 4;
    return data + offset;
}

COLORREF GetPixel(IN HDC hdc, IN int x, IN int y)
{
    const unsigned char *data = getPixelData(hdc, x, y);
    if (!data)
        return 0;
    // GDI_BMP_ARGB32 is created with kCGImageAlphaPremultipliedFirst |
    // kCGBitmapByteOrder32Little, i.e. premultiplied BGRA in memory;
    // un-premultiply to get the straight COLORREF back.
    unsigned int b = data[0];
    unsigned int g = data[1];
    unsigned int r = data[2];
    unsigned int a = data[3];
    if (a != 0xFF)
    {
        if (a == 0)
            return 0;
        r = r * 255 / a;
        g = g * 255 / a;
        b = b * 255 / a;
    }
    return RGBA(r, g, b, a);
}

COLORREF SetPixel(IN HDC hdc, IN int x, IN int y, IN COLORREF color)
{
    COLORREF ret = GetPixel(hdc, x, y);
    CairoColor cr(color);
    if(!hdc->cgCtx) return ret;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGContextSetRGBFillColor(ctx, cr.r, cr.g, cr.b, cr.a);
    CGContextSetShouldAntialias(ctx, false);
    CGContextFillRect(ctx, CGRectMake(x, y, 1.0, 1.0));
    CGContextRestoreGState(ctx);
    return ret;
}

UINT WINAPI RealizePalette(_In_ HDC hdc)
{
    return 0;
}

HPALETTE WINAPI SelectPalette(_In_ HDC hdc, _In_ HPALETTE hPal, _In_ BOOL bForceBkgd)
{
    return nullptr;
}

BOOL WINAPI DPtoLP(HDC hdc,          // handle to device context
                   LPPOINT lpPoints, // array of points
                   int nCount        // count of points in array
)
{
    if (!hdc || !lpPoints || nCount <= 0)
        return FALSE;
    CGAffineTransform total = calc_total(hdc); // logical -> device
    if (!CGAffineTransformIsInvertible(total))
        return FALSE; // non-invertible transform
    CGAffineTransform inv = CGAffineTransformInvert(total);
    for (int i = 0; i < nCount; i++)
    {
        CGPoint p = CGPointApplyAffineTransform(CGPointMake((CGFloat)lpPoints[i].x, (CGFloat)lpPoints[i].y), inv);
        lpPoints[i].x = (LONG)floor(p.x + 0.5);
        lpPoints[i].y = (LONG)floor(p.y + 0.5);
    }
    return TRUE;
}

BOOL WINAPI LPtoDP(HDC hdc,          // handle to device context
                   LPPOINT lpPoints, // array of points
                   int nCount        // count of points in array
)
{
    if (!hdc || !lpPoints || nCount <= 0)
        return FALSE;
    CGAffineTransform total = calc_total(hdc); // logical -> device
    for (int i = 0; i < nCount; i++)
    {
        CGPoint p = CGPointApplyAffineTransform(CGPointMake((CGFloat)lpPoints[i].x, (CGFloat)lpPoints[i].y), total);
        lpPoints[i].x = (LONG)floor(p.x + 0.5);
        lpPoints[i].y = (LONG)floor(p.y + 0.5);
    }
    return TRUE;
}

BOOL WINAPI GetCharWidthA(_In_ HDC hdc, _In_ UINT iFirst, _In_ UINT iLast, _Out_writes_(iLast + 1 - iFirst) LPINT lpBuffer)
{
    if (!hdc || !lpBuffer || iFirst > iLast || iLast > 0x10FFFF)
        return FALSE;
    for (UINT c = iFirst; c <= iLast; c++)
    {
        // swinx's "A" APIs treat strings as UTF-8 (see TextOutA/
        // GetTextExtentPoint32A): encode the code point to a whole UTF-8
        // character via uniconv before measuring it.
        uint32_t uch = c;
        char buf[4];
        /* the NUL code point has no glyph; guard it explicitly since
           UTF8FromUTF32 now converts embedded NULs like Win32 does */
        size_t len = (uch == 0) ? 0 : swinx::UTF8FromUTF32(&uch, 1, buf, 4);
        int width = 0;
        if (len > 0)
        {
            SIZE sz;
            if (!GetTextExtentPoint32A(hdc, buf, (int)len, &sz))
                return FALSE;
            width = sz.cx;
        }
        // len == 0 only for the NUL code point, which has no glyph.
        lpBuffer[c - iFirst] = width;
    }
    return TRUE;
}

BOOL WINAPI GetCharWidthW(_In_ HDC hdc, _In_ UINT iFirst, _In_ UINT iLast, _Out_writes_(iLast + 1 - iFirst) LPINT lpBuffer)
{
    if (!hdc || !lpBuffer || iFirst > iLast)
        return FALSE;
    for (UINT c = iFirst; c <= iLast; c++)
    {
        SIZE sz;
        WCHAR ch = (WCHAR)c;
        if (!GetTextExtentPoint32W(hdc, &ch, 1, &sz))
            return FALSE;
        lpBuffer[c - iFirst] = sz.cx;
    }
    return TRUE;
}

HDC WINAPI CreateICA(LPCSTR lpszDriver,    // driver name
                     LPCSTR lpszDevice,    // device name
                     LPCSTR lpszOutput,    // port or file name
                     CONST void *lpdvmInit // optional initialization data
)
{
    return CreateCompatibleDC(0);
}

HDC WINAPI CreateICW(LPCWSTR lpszDriver,   // driver name
                     LPCWSTR lpszDevice,   // device name
                     LPCWSTR lpszOutput,   // port or file name
                     CONST void *lpdvmInit // optional initialization data
)
{
    std::string strDriver, strDevice, strOutput;
    tostring(lpszDriver, -1, strDriver);
    tostring(lpszDevice, -1, strDevice);
    tostring(lpszOutput, -1, strOutput);
    return CreateICA(strDriver.c_str(), strDevice.c_str(), strOutput.c_str(), lpdvmInit);
}

#if defined(CAIRO_HAS_QUARTZ_FONT) && CAIRO_HAS_QUARTZ_FONT
extern int macos_register_font(const char *path);
#endif
int AddFontResourceExA(LPCSTR lpszFilename, // font file name
                       DWORD fl,            // font characteristics
                       PVOID pdv            // reserved
)
{
    // The font file is registered in two independent font subsystems:
    //
    // 1. CoreText (process scope): makes the font visible to CoreGraphics /
    //    CoreText based text rendering, which is what the apple gdi backend
    //    itself uses.
    //
    // 2. fontconfig (application fonts): SOUI's skia renderer resolves
    //    typefaces with SkTypeface::CreateFromName, which on non-Windows
    //    platforms goes through fontconfig (linked via swinx).  Without this
    //    registration a font added at runtime is invisible to skia rendering.
    //
    // A font that at least one of the two accepted is reported as success.
    BOOL ok = FALSE;

    // --- 1. CoreText registration -------------------------------------
    CFStringRef cfName = CFStringCreateWithCString(kCFAllocatorDefault, lpszFilename, kCFStringEncodingUTF8);
    if (cfName)
    {
        CFURLRef url = CFURLCreateWithFileSystemPath(kCFAllocatorDefault, cfName, kCFURLPOSIXPathStyle, false);
        CFRelease(cfName);
        if (url)
        {
            CFErrorRef err = NULL;
            if (CTFontManagerRegisterFontsForURL(url, kCTFontManagerScopeProcess, &err))
            {
                ok = TRUE;
            }
            else
            {
                SLOG_STMW() << "CTFontManagerRegisterFontsForURL failed for " << lpszFilename;
                if (err)
                    CFRelease(err);
            }
            CFRelease(url);
        }
    }

    // --- 2. fontconfig registration -----------------------------------
    FcConfig *config = FcConfigGetCurrent();
    if (!config)
    {
        SLOG_STMW() << "Failed to get current Fontconfig configuration";
        return ok ? TRUE : FALSE;
    }

    if (FcConfigAppFontAddFile(config, (const FcChar8 *)lpszFilename))
    {
        ok = TRUE;
    }
    else if (FcConfigAppFontAddDir(config, (const FcChar8 *)lpszFilename))
    {
        // tolerate a directory path as well
        ok = TRUE;
    }
    else
    {
        SLOG_STMW() << "fontconfig rejected font file: " << lpszFilename;
    }
    return ok ? TRUE : FALSE;
}

int AddFontResourceA(LPCSTR lpszFilename)
{
    return AddFontResourceExA(lpszFilename, 0, 0);
}

int AddFontResourceW(LPCWSTR lpszFilename)
{
    std::string str;
    tostring(lpszFilename, -1, str);
    return AddFontResourceExA(str.c_str(), 0, 0);
}

int AddFontResourceExW(LPCWSTR lpszFilename, // font file name
                       DWORD fl,             // font characteristics
                       PVOID pdv             // reserved
)
{
    std::string str;
    tostring(lpszFilename, -1, str);
    return AddFontResourceExA(str.c_str(), fl, pdv);
}

/* Memory-resident fonts (WebKit's @font-face path) go straight into CoreText:
 * CTFontManagerRegisterGraphicsFont takes a CGFontRef built from the buffer,
 * unlike the file based registration above which also feeds fontconfig. */
struct FontMemResource
{
    CGFontRef font;
};

HANDLE WINAPI AddFontMemResourceEx(PVOID pFileView, DWORD cjSize, PVOID pvReserved, DWORD *pNumFonts)
{
    (void)pvReserved;
    if (pNumFonts)
        *pNumFonts = 0;
    if (!pFileView || !cjSize)
        return NULL;

    CFDataRef data = CFDataCreate(kCFAllocatorDefault, (const UInt8 *)pFileView, (CFIndex)cjSize);
    if (!data)
        return NULL;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CFRelease(data);
    if (!provider)
        return NULL;

    CGFontRef font = CGFontCreateWithDataProvider(provider);
    CGDataProviderRelease(provider);
    if (!font)
        return NULL;

    CFErrorRef error = NULL;
    if (!CTFontManagerRegisterGraphicsFont(font, &error))
    {
        SLOG_STMW() << "CTFontManagerRegisterGraphicsFont failed";
        if (error)
            CFRelease(error);
        CGFontRelease(font);
        return NULL;
    }

    FontMemResource *resource = new FontMemResource;
    resource->font = font;
    if (pNumFonts)
        *pNumFonts = 1;
    return (HANDLE)resource;
}

BOOL WINAPI RemoveFontMemResourceEx(HANDLE hFontResource)
{
    FontMemResource *resource = (FontMemResource *)hFontResource;
    if (!resource)
        return FALSE;
    CTFontManagerUnregisterGraphicsFont(resource->font, NULL);
    CGFontRelease(resource->font);
    delete resource;
    return TRUE;
}

// ========================================================================
// Path API Implementation
// ========================================================================

BOOL BeginPath(HDC hdc)
{
    if (!hdc || !hdc->cgCtx)
        return FALSE;
    if (hdc->recordedPath)
    {
        CGPathRelease(hdc->recordedPath);
        hdc->recordedPath = nullptr;
    }
    // Save current point before clearing path (mirrors cairo's BeginPath).
    bool hasCurrentPt = !CGContextIsPathEmpty(hdc->cgCtx);
    CGPoint currentPt;
    if (hasCurrentPt)
        currentPt = CGContextGetPathCurrentPoint(hdc->cgCtx);
    CGContextBeginPath(hdc->cgCtx);
    if (hasCurrentPt)
        CGContextMoveToPoint(hdc->cgCtx, currentPt.x, currentPt.y);
    hdc->pathRecording = TRUE;
    return TRUE;
}

BOOL EndPath(HDC hdc)
{
    if (!hdc || !hdc->cgCtx || !hdc->pathRecording)
        return FALSE;
    // Copy path from ctx to recordedPath, similar to cairo_copy_path.
    // Note: do NOT clear the ctx path (no CGContextBeginPath) — the current
    // point must survive EndPath so GetCurrentPositionEx reflects the last
    // text/figure position, matching cairo's behavior.
    if (hdc->recordedPath)
    {
        CGPathRelease(hdc->recordedPath);
        hdc->recordedPath = nullptr;
    }
    hdc->recordedPath = CGContextCopyPath(hdc->cgCtx);
    hdc->pathRecording = FALSE;
    return hdc->recordedPath != nullptr;
}

BOOL AbortPath(HDC hdc)
{
    if (!hdc)
        return FALSE;
    if (hdc->recordedPath)
    {
        CGPathRelease(hdc->recordedPath);
        hdc->recordedPath = nullptr;
    }
    hdc->pathRecording = FALSE;
    if (hdc->cgCtx)
        CGContextBeginPath(hdc->cgCtx);
    return TRUE;
}

BOOL CloseFigure(HDC hdc)
{
    if (!hdc || !hdc->cgCtx)
        return FALSE;
    CGContextClosePath(hdc->cgCtx);
    return TRUE;
}

BOOL StrokePath(HDC hdc)
{
    if (!hdc || !hdc->cgCtx || !hdc->recordedPath)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, hdc->recordedPath);
    CGRect bb = CGPathGetBoundingBox(hdc->recordedPath);
    DrawPathStroke(ctx, hdc, bb.size.width, bb.size.height, bb.origin.x, bb.origin.y);
    CGContextRestoreGState(ctx);
    CGPathRelease(hdc->recordedPath);
    hdc->recordedPath = nullptr;
    return TRUE;
}

BOOL FillPath(HDC hdc)
{
    if (!hdc || !hdc->cgCtx || !hdc->recordedPath)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, hdc->recordedPath);
    CGRect bb = CGPathGetBoundingBox(hdc->recordedPath);
    if (ApplyBrush(hdc, (HBRUSH)hdc->brush, bb.size.width, bb.size.height, bb.origin.x, bb.origin.y))
    {
        ApplyRop2(ctx, hdc->rop2);
        CGContextFillPath(ctx);
    }
    CGContextRestoreGState(ctx);
    CGPathRelease(hdc->recordedPath);
    hdc->recordedPath = nullptr;
    return TRUE;
}

BOOL StrokeAndFillPath(HDC hdc)
{
    if (!hdc || !hdc->cgCtx || !hdc->recordedPath)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, hdc->recordedPath);
    CGRect bb = CGPathGetBoundingBox(hdc->recordedPath);

    DrawPathFillStroke(ctx, hdc, bb.size.width, bb.size.height, bb.origin.x, bb.origin.y);
    CGContextRestoreGState(ctx);
    CGPathRelease(hdc->recordedPath);
    hdc->recordedPath = nullptr;
    return TRUE;
}

namespace
{
struct AppleRegionSpan
{
    int l, r, top;
};
} // namespace

// 这里不能走 GetClipRgn：它只能给出裁剪的包围盒，弧线/圆角矩形会被
// 放大成矩形区域（仪表盘的彩色圆弧会填满整个方框）。区域按像素集合定义，
// 所以把路径栅格化成 8 位掩膜，再逐行合并成矩形，与 cairo 后端同构。
HRGN PathToRegion(HDC hdc)
{
    if (!hdc || !hdc->cgCtx || !hdc->recordedPath)
        return nullptr;
    CGPathRef path = hdc->recordedPath;
    hdc->recordedPath = nullptr;

    CGRect bb = CGPathGetPathBoundingBox(path);
    int left = (int)floor(bb.origin.x), top = (int)floor(bb.origin.y);
    int right = (int)ceil(CGRectGetMaxX(bb)), bottom = (int)ceil(CGRectGetMaxY(bb));
    if (right <= left || bottom <= top)
    {
        CGPathRelease(path);
        return CreateRectRgn(0, 0, 0, 0); // 空路径 -> 空区域
    }

    int wid = right - left, hei = bottom - top;
    std::vector<unsigned char> bits((size_t)wid * hei, 0);
    CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
    CGContextRef mc = CGBitmapContextCreate(bits.data(), wid, hei, 8, wid, gray, kCGImageAlphaNone);
    CGColorSpaceRelease(gray);
    if (!mc)
    {
        CGPathRelease(path);
        return CreateRectRgn(left, top, right, bottom); // 退化为包围盒
    }
    CGContextSetShouldAntialias(mc, false); // 区域是像素集合，没有半覆盖
    CGContextSetGrayFillColor(mc, 1.0, 1.0);
    CGContextTranslateCTM(mc, -left, -top);
    CGContextAddPath(mc, path);
    CGContextFillPath(mc); // nonzero winding，对应 GDI 的 WINDING 填充模式
    CGContextRelease(mc);
    CGPathRelease(path);

    std::vector<RECT> rects;
    std::vector<AppleRegionSpan> open, cur;
    for (int r = 0; r < hei; r++)
    {
        // 位图首行是图像顶部，而 CG 设备原点在左下角：行序与路径 y 相反
        int y = top + (hei - 1 - r);
        cur.clear();
        const unsigned char *row = bits.data() + (size_t)r * wid;
        for (int x = 0; x < wid;)
        {
            while (x < wid && row[x] == 0) x++;
            if (x >= wid) break;
            int start = x;
            while (x < wid && row[x] != 0) x++;
            cur.push_back({start, x, y});
        }
        for (AppleRegionSpan &s : cur)
        {
            for (AppleRegionSpan &o : open)
            {
                if (o.top >= 0 && o.l == s.l && o.r == s.r)
                {
                    s.top = o.top;
                    o.top = -1; // 标记为已续接
                    break;
                }
            }
        }
        // y 在这一循环里是递减的（行序与 GDI 的 y 相反），o.top 记的是同段
        // 起始行那只更大的 y；RECT 必须给出 top < bottom，所以收口行的 y+1
        // 才是 top，起始行的 o.top+1 才是 bottom（区间半开，下界不含）。
        for (const AppleRegionSpan &o : open)
            if (o.top >= 0)
                rects.push_back({left + o.l, y + 1, left + o.r, o.top + 1});
        open.swap(cur);
    }
    for (const AppleRegionSpan &o : open)
        rects.push_back({left + o.l, top, left + o.r, o.top + 1});

    HRGN hrgn = CreateRectRgn(0, 0, 0, 0);
    if (rects.empty())
        return hrgn;

    DWORD dwSize = FIELD_OFFSET(RGNDATA, Buffer) + (DWORD)rects.size() * sizeof(RECT);
    RGNDATA *pData = (RGNDATA *)malloc(dwSize);
    pData->rdh.dwSize = dwSize;
    pData->rdh.iType = RDH_RECTANGLES;
    pData->rdh.nCount = (DWORD)rects.size();
    pData->rdh.nRgnSize = (DWORD)rects.size() * sizeof(RECT);
    pData->rdh.rcBound.left = left;
    pData->rdh.rcBound.top = top;
    pData->rdh.rcBound.right = right;
    pData->rdh.rcBound.bottom = bottom;
    memcpy(pData->Buffer, rects.data(), rects.size() * sizeof(RECT));
    HRGN rgnSrc = ExtCreateRegion(nullptr, dwSize, pData);
    free(pData);
    if (rgnSrc)
    {
        CombineRgn(hrgn, rgnSrc, nullptr, RGN_COPY);
        DeleteObject(rgnSrc);
    }
    return hrgn;
}

struct AppleGetPathData {
    LPPOINT lpPoints;
    LPBYTE lpTypes;
    int nSize;
    int pointIndex;
    bool hasPendingMove;
    POINT pendingMove;
};

// 输出挂起的 MOVE_TO 顶点。MOVE_TO 先挂起、等后续元素接上再输出：CGPathApply
// 里末尾悬空的 move（后面没有线段/曲线）在 Win32 GetPath 里不算图元。
// TextOutA 记完字形轮廓后会 move 回旧当前点（路径原本为空时移到 (0,0)），
// 这段还原 move 就落在路径末尾，若不丢弃，调用方会多看到一个原点顶点。
// cairo 后端 GetPath 已在计数/填充两处做同样的末尾悬空 move 过滤，这里对齐。
static void apple_flush_pending_move(AppleGetPathData *d) {
    if (!d || !d->hasPendingMove) return;
    if (d->lpPoints && d->lpTypes && d->pointIndex < d->nSize) {
        d->lpPoints[d->pointIndex] = d->pendingMove;
        d->lpTypes[d->pointIndex] = PT_MOVETO;
    }
    d->pointIndex++;
    d->hasPendingMove = false;
}

static void apple_emit_point(AppleGetPathData *d, CGPoint pt, BYTE type) {
    if (d->lpPoints && d->lpTypes && d->pointIndex < d->nSize) {
        d->lpPoints[d->pointIndex].x = (LONG)pt.x;
        d->lpPoints[d->pointIndex].y = (LONG)pt.y;
        d->lpTypes[d->pointIndex] = type;
    }
    d->pointIndex++;
}

static void apple_get_path_applier(void *info, const CGPathElement *element) {
    AppleGetPathData *d = (AppleGetPathData*)info;
    if (!d || (d->lpPoints && d->pointIndex >= d->nSize)) return;
    
    switch(element->type) {
        case kCGPathElementMoveToPoint:
            // 新的 move 到来说明上一个挂起 move 后面还有元素，不是悬空的，
            // 先把它输出，再把当前 move 挂起。
            apple_flush_pending_move(d);
            d->pendingMove.x = (LONG)element->points[0].x;
            d->pendingMove.y = (LONG)element->points[0].y;
            d->hasPendingMove = true;
            break;
        case kCGPathElementAddLineToPoint:
            apple_flush_pending_move(d);
            apple_emit_point(d, element->points[0], PT_LINETO);
            break;
        case kCGPathElementAddQuadCurveToPoint:
            apple_flush_pending_move(d);
            apple_emit_point(d, element->points[0], PT_BEZIERTO);
            apple_emit_point(d, element->points[1], PT_BEZIERTO);
            apple_emit_point(d, element->points[1], PT_BEZIERTO);
            break;
        case kCGPathElementAddCurveToPoint:
            apple_flush_pending_move(d);
            apple_emit_point(d, element->points[0], PT_BEZIERTO);
            apple_emit_point(d, element->points[1], PT_BEZIERTO);
            apple_emit_point(d, element->points[2], PT_BEZIERTO);
            break;
        case kCGPathElementCloseSubpath:
            // close 也意味着前一个挂起 move 不是末尾悬空的图元。
            apple_flush_pending_move(d);
            if (d->lpTypes && d->pointIndex > 0)
                d->lpTypes[d->pointIndex - 1] |= PT_CLOSEFIGURE;
            break;
    }
}

BOOL SelectClipPath(HDC hdc, int mode)
{
    if (!hdc || !hdc->cgCtx || !hdc->recordedPath)
        return FALSE;
    CGContextRef ctx = hdc->cgCtx;
    CGPathRef saved_path = hdc->recordedPath;
    hdc->recordedPath = nullptr;
    
    switch (mode)
    {
    case RGN_AND:
        CGContextAddPath(ctx, saved_path);
        CGContextClip(ctx);
        break;
    case RGN_OR:
    case RGN_XOR:
    case RGN_DIFF:
    {
        HRGN hrgn1 = CreateRectRgn(0, 0, 0, 0);
        GetClipRgn(hdc, hrgn1);
        CGContextSaveGState(ctx);
        CGContextResetClip(ctx);
        CGContextAddPath(ctx, saved_path);
        CGContextClip(ctx);
        HRGN hrgn2 = CreateRectRgn(0, 0, 0, 0);
        GetClipRgn(hdc, hrgn2);
        CombineRgn(hrgn1, hrgn1, hrgn2, mode);
        CGContextRestoreGState(ctx);
        SelectClipRgn(hdc, hrgn1);
        DeleteObject(hrgn1);
        DeleteObject(hrgn2);
        break;
    }
    case RGN_COPY:
    default:
        CGContextResetClip(ctx);
        CGContextAddPath(ctx, saved_path);
        CGContextClip(ctx);
        break;
    }
    CGPathRelease(saved_path);
    return TRUE;
}

BOOL WidenPath(HDC hdc)
{
    // 需要打印机 DC 的「路径转轮廓」语义（按画笔宽度加粗后再填充），
    // CoreGraphics 后端没有对应实现。
    (void)hdc;
    return FALSE;
}

int GetPath(HDC hdc, LPPOINT lpPoints, LPBYTE lpTypes, int nSize)
{
    if (!hdc || !hdc->recordedPath)
        return -1;
    AppleGetPathData d;
    d.lpPoints = nullptr;
    d.lpTypes = nullptr;
    d.nSize = 0;
    d.pointIndex = 0;
    d.hasPendingMove = false;
    d.pendingMove.x = 0;
    d.pendingMove.y = 0;
    CGPathApply(hdc->recordedPath, &d, apple_get_path_applier);
    int total = d.pointIndex;
    if (!lpPoints || !lpTypes || nSize == 0)
        return total;
    if (nSize < total)
        return total;
    d.lpPoints = lpPoints;
    d.lpTypes = lpTypes;
    d.nSize = nSize;
    d.pointIndex = 0;
    d.hasPendingMove = false;
    CGPathApply(hdc->recordedPath, &d, apple_get_path_applier);
    return d.pointIndex;
}

BOOL PolyDraw(HDC hdc, LPPOINT lppt, LPBYTE lpbTypes, int cpt)
{
    if (!hdc || !lppt || !lpbTypes || cpt <= 0)
        return FALSE;
    if (!hdc->cgCtx) return FALSE;
    CGContextRef ctx = hdc->cgCtx;

    for (int i = 0; i < cpt; i++)
    {
        BYTE type = lpbTypes[i];
        POINT pt = lppt[i];

        if (type & PT_MOVETO)
        {
            CGContextMoveToPoint(ctx, pt.x, pt.y);
        }
        else if (type & PT_LINETO)
        {
            CGContextAddLineToPoint(ctx, pt.x, pt.y);
        }
        else if (type & PT_BEZIERTO)
        {
            if (i + 2 < cpt && (lpbTypes[i + 1] & PT_BEZIERTO) && (lpbTypes[i + 2] & PT_BEZIERTO))
            {
                POINT pt1 = lppt[i + 1];
                POINT pt2 = lppt[i + 2];
                CGContextAddCurveToPoint(ctx, pt.x, pt.y, pt1.x, pt1.y, pt2.x, pt2.y);
                i += 2;
            }
        }

        if (type & PT_CLOSEFIGURE)
        {
            CGContextClosePath(ctx);
        }
    }

    if (hdc->pathRecording)
        return TRUE;

    CGRect bb = CGContextGetPathBoundingBox(ctx);
    CGContextSaveGState(ctx);
    DrawPathStroke(ctx, hdc, bb.size.width, bb.size.height, bb.origin.x, bb.origin.y);
    CGContextRestoreGState(ctx);
    return TRUE;
}

BOOL SetMiterLimit(HDC hdc, FLOAT eNewLimit, PFLOAT peOldLimit)
{
    if (!hdc)
        return FALSE;
    if (!hdc->cgCtx) return FALSE;
    CGFloat oldLimit = hdc->miterLimit;
    if (peOldLimit) *peOldLimit = (FLOAT)oldLimit;
    {
        CGContextSetMiterLimit(hdc->cgCtx, eNewLimit);
        hdc->miterLimit = eNewLimit;
    }    
    return TRUE;
}

BOOL GetMiterLimit(HDC hdc, PFLOAT peLimit)
{
    if (!hdc || !peLimit)
        return FALSE;
    if (!hdc->cgCtx) return FALSE;
    *peLimit = hdc->miterLimit;
    return TRUE;
}

