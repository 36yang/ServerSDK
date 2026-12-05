/*
 * @Author: Yangchuang
 * @Date: 2026-09-04
 *
 * 使用 Windows 自带 GDI (GetGlyphOutline + GGO_GRAY8_BITMAP) 渲染字形，
 * 并通过 ImFontLoader 接口接入 Dear ImGui 1.92+ 的新字体系统。
 *
 * 关键设计：
 *  - AddFontMemResourceEx : 把 TTF/OTF 字节注册为会话私有字体，供 CreateFontIndirect 按名选中。
 *  - 解析 TTF "name" 表    : 得到字体的 Family Name（用于 CreateFontIndirect 的 lfFaceName）。
 *  - GetGlyphOutlineW      : 按需光栅化单个字符为 8bit 灰度位图（GDI 内部已做抗锯齿）。
 *  - ImFontAtlasPackAddRect / ImFontAtlasBakedSetFontGlyphBitmap : 把位图打包进当前图集，
 *    纹理不足时 imgui 核心会自动增长 / 新建纹理（多图集），并交由 OpenGL3 后端上传。
 */

#include "GdiFontLoader.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>
#include <cstdint>

// ----------------------------------------------------------------------------
// 工具函数
// ----------------------------------------------------------------------------
static uint16_t ReadBE16(const unsigned char* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t ReadBE32(const unsigned char* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]; }

// 复制宽字符串到定长缓冲，确保以 '\0' 结尾。
static void CopyFaceName(WCHAR* dst, int dstMax, const WCHAR* src)
{
    int i = 0;
    for (; i < dstMax - 1 && src[i] != 0; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

// ----------------------------------------------------------------------------
// 解析 TTF/OTF 的 "name" 表，取 Family Name（nameID == 1 优先，16 兜底）。
// 输出为 UTF-16LE 的 WCHAR。返回 false 表示解析失败。
// ----------------------------------------------------------------------------
static bool GdiParseFontFamilyName(const unsigned char* data, int dataSize, WCHAR* outName, int outNameMax)
{
    if (data == NULL || dataSize < 12)
        return false;

    const unsigned char* sfnt = data;   // 单字体 .ttf/.otf：sfnt offset table 就在文件开头

    // TrueType Collection (.ttc)：文件头是 'ttcf'，其后是每个字体的表目录偏移数组。
    // 取第一个字体（通常是 Regular 常规体）的表目录作为解析入口。
    if (ReadBE32(data) == 0x74746366) // 'ttcf'
    {
        if (dataSize < 16)
            return false;
        const uint32_t numFonts = ReadBE32(data + 8);
        if (numFonts == 0)
            return false;
        const uint32_t firstOffset = ReadBE32(data + 12);   // 第一个字体的表目录偏移
        if (firstOffset + 12 > (uint32_t)dataSize)
            return false;
        sfnt = data + firstOffset;
    }

    const uint16_t numTables = ReadBE16(sfnt + 4);
    if (numTables == 0 || (int)(sfnt - data) + 12 + (int)numTables * 16 > dataSize)
        return false;

    const unsigned char* nameTable = NULL;
    uint32_t nameTableSize = 0;
    for (uint16_t i = 0; i < numTables; i++)
    {
        const unsigned char* rec = sfnt + 12 + i * 16;
        if (memcmp(rec, "name", 4) == 0)
        {
            // 注意：.ttc 内各表的 offset 字段是相对整个文件的绝对偏移（而非相对 sfnt 表目录），
            // 因此以 data（文件头）为基准，不能用 sfnt。单字体 .ttf 时 sfnt == data，两者等价。
            const uint32_t tableOff = ReadBE32(rec + 8);
            nameTableSize = ReadBE32(rec + 12);
            if (tableOff + nameTableSize <= (uint32_t)dataSize)
                nameTable = data + tableOff;
            break;
        }
    }
    if (nameTable == NULL || nameTableSize < 6)
        return false;

    const uint16_t count = ReadBE16(nameTable + 2);
    const uint16_t stringOffset = ReadBE16(nameTable + 4);
    const unsigned char* strings = nameTable + stringOffset;

    // 打分选择最合适的 name 记录：
    //   platform 3 (Windows) > 0 (Unicode) > 1 (Mac)
    //   encoding 1 (UTF-16BE) 优先，10 (full) 次之
    //   language 0x0409 (English) 优先，便于 CreateFontIndirectW 稳定匹配
    //   nameID 1 (family) 优先，16 (typographic family) 次之
    int bestPriority = -1;
    WCHAR bestName[32] = { 0 };

    for (uint16_t i = 0; i < count; i++)
    {
        const unsigned char* nr = nameTable + 6 + i * 12;
        const uint16_t platform = ReadBE16(nr + 0);
        const uint16_t encoding = ReadBE16(nr + 2);
        const uint16_t language = ReadBE16(nr + 4);
        const uint16_t nameId   = ReadBE16(nr + 6);
        const uint16_t length   = ReadBE16(nr + 8);
        const uint16_t offset   = ReadBE16(nr + 10);

        if (nameId != 1 && nameId != 16)
            continue;

        int priority = 0;
        if (platform == 3)       priority += 100;
        else if (platform == 0)  priority += 50;
        else if (platform == 1)  priority += 30;
        else continue;

        if (encoding == 1)       priority += 10;
        else if (encoding == 10) priority += 5;
        else if (platform == 1)  priority += 2;   // Mac 平台非 UTF-16，跳过（下面会 continue）
        else continue;

        if (language == 0x0409)  priority += 3;   // 英文 Family Name 优先

        // 仅解析 Unicode(UTF-16BE) 记录
        if ((platform == 3 || platform == 0) && (uint32_t)stringOffset + offset + length <= nameTableSize)
        {
            if (nameId == 1) priority += 1;
            if (priority > bestPriority)
            {
                const unsigned char* str = strings + offset;
                int n = length / 2;
                if (n > outNameMax - 1) n = outNameMax - 1;
                WCHAR tmp[32];
                for (int k = 0; k < n; k++)
                    tmp[k] = (WCHAR)((str[k * 2] << 8) | str[k * 2 + 1]);
                tmp[n] = 0;
                if (n > 0)
                {
                    bestPriority = priority;
                    memcpy(bestName, tmp, sizeof(WCHAR) * (n + 1));
                }
            }
        }
    }

    if (bestPriority < 0)
        return false;

    CopyFaceName(outName, outNameMax, bestName);
    return true;
}

// ----------------------------------------------------------------------------
// 后端私有数据结构
// ----------------------------------------------------------------------------

// 每个字体源（ImFontConfig）一份，存于 src->FontLoaderData。
struct GdiFontSrcData
{
    HANDLE          MemFont;                // AddFontMemResourceEx 的句柄
    unsigned char*  FontCopy;               // 自持的一份字体数据副本（生命周期可控）
    WCHAR           FaceName[LF_FACESIZE];  // Family Name
    HDC             RefHdc;                 // 参考 DC（仅用于 ContainsGlyph 查询）
    HFONT           RefFont;
};

// 每个 (baked * source) 一份，存于 FontBakedSrcLoaderDataSize 指定的缓冲区。
struct GdiFontBakedSrcData
{
    HDC             Hdc;                    // 已选入 Font 的 DC
    HFONT           Font;                   // 按 size * density * ExtraSizeScale 创建的字体
    float           InvDensity;             // 1.0f / (RasterizerDensity * baked->RasterizerDensity)
};

// 单位矩阵（GetGlyphOutline 用）
static const MAT2 g_matIdentity = { { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };

// ----------------------------------------------------------------------------
// LoaderInit / LoaderShutdown
// ----------------------------------------------------------------------------
static bool ImGui_Gdi_LoaderInit(ImFontAtlas* atlas)
{
    IM_UNUSED(atlas);
    return true;
}

static void ImGui_Gdi_LoaderShutdown(ImFontAtlas* atlas)
{
    IM_UNUSED(atlas);
}

// ----------------------------------------------------------------------------
// FontSrcInit / FontSrcDestroy
// ----------------------------------------------------------------------------
static bool ImGui_Gdi_FontSrcInit(ImFontAtlas* atlas, ImFontConfig* src)
{
    IM_UNUSED(atlas);
    if (src->FontData == NULL || src->FontDataSize <= 0)
        return false;

    GdiFontSrcData* sd = IM_NEW(GdiFontSrcData)();

    // 1) 自持一份字体数据副本，避免依赖 imgui 对 FontData 的生命周期。
    sd->FontCopy = (unsigned char*)IM_ALLOC((size_t)src->FontDataSize);
    memcpy(sd->FontCopy, src->FontData, (size_t)src->FontDataSize);

    // 2) 注册为会话私有字体
    DWORD numFonts = 0;
    sd->MemFont = AddFontMemResourceEx(sd->FontCopy, (DWORD)src->FontDataSize, NULL, &numFonts);
    if (sd->MemFont == NULL)
    {
        IM_FREE(sd->FontCopy);
        IM_DELETE(sd);
        return false;
    }

    // 3) 解析 Family Name
    if (!GdiParseFontFamilyName(sd->FontCopy, src->FontDataSize, sd->FaceName, LF_FACESIZE))
    {
        RemoveFontMemResourceEx(sd->MemFont);
        IM_FREE(sd->FontCopy);
        IM_DELETE(sd);
        return false;
    }

    // 4) 建立一个参考 DC + 字体，供 ContainsGlyph 查询（任意尺寸皆可）
    sd->RefHdc = CreateCompatibleDC(NULL);
    if (sd->RefHdc != NULL)
    {
        LOGFONTW lf = {};
        lf.lfHeight = -16;
        lf.lfCharSet = DEFAULT_CHARSET;
        CopyFaceName(lf.lfFaceName, LF_FACESIZE, sd->FaceName);
        sd->RefFont = CreateFontIndirectW(&lf);
        if (sd->RefFont != NULL)
            SelectObject(sd->RefHdc, sd->RefFont);
    }

    src->FontLoaderData = sd;

    // 5) 合并模式下补齐 SizePixels（与 stb 行为一致）
    if (src->MergeMode && src->SizePixels == 0.0f && src->DstFont && src->DstFont->Sources.Size > 0)
        src->SizePixels = src->DstFont->Sources[0]->SizePixels;

    return true;
}

static void ImGui_Gdi_FontSrcDestroy(ImFontAtlas* atlas, ImFontConfig* src)
{
    IM_UNUSED(atlas);
    GdiFontSrcData* sd = (GdiFontSrcData*)src->FontLoaderData;
    if (sd == NULL)
        return;

    if (sd->RefHdc != NULL)
    {
        SelectObject(sd->RefHdc, GetStockObject(SYSTEM_FONT)); // 先取消选中再删除
        DeleteDC(sd->RefHdc);
    }
    if (sd->RefFont != NULL)
        DeleteObject(sd->RefFont);
    if (sd->MemFont != NULL)
        RemoveFontMemResourceEx(sd->MemFont);
    if (sd->FontCopy != NULL)
        IM_FREE(sd->FontCopy);

    IM_DELETE(sd);
    src->FontLoaderData = NULL;
}

// ----------------------------------------------------------------------------
// FontSrcGetGlyphIndexFromCodepoint / FontSrcContainsGlyph
// ----------------------------------------------------------------------------
static int ImGui_Gdi_FontSrcGetGlyphIndexFromCodepoint(ImFontAtlas* atlas, ImFontConfig* src, ImWchar codepoint)
{
    IM_UNUSED(atlas);
    GdiFontSrcData* sd = (GdiFontSrcData*)src->FontLoaderData;
    if (sd == NULL || sd->RefHdc == NULL)
        return 0;

    WCHAR ch = (WCHAR)codepoint;
    WORD glyphIndex = 0;
    if (GetGlyphIndicesW(sd->RefHdc, &ch, 1, &glyphIndex, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR)
        return 0;
    if (glyphIndex == 0xFFFF)
        return 0;
    return (int)glyphIndex;
}

static bool ImGui_Gdi_FontSrcContainsGlyph(ImFontAtlas* atlas, ImFontConfig* src, int glyph_index)
{
    IM_UNUSED(atlas);
    IM_UNUSED(src);
    return glyph_index > 0 && glyph_index != 0xFFFF;
}

// ----------------------------------------------------------------------------
// FontBakedInit / FontBakedDestroy
// ----------------------------------------------------------------------------
static bool ImGui_Gdi_FontBakedInit(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* loader_data_for_baked_src)
{
    IM_UNUSED(atlas);
    GdiFontSrcData* sd = (GdiFontSrcData*)src->FontLoaderData;
    GdiFontBakedSrcData* bd = (GdiFontBakedSrcData*)loader_data_for_baked_src;
    memset(bd, 0, sizeof(*bd)); // 该缓冲由 imgui 分配，未初始化，必须清零

    const float density = src->RasterizerDensity * baked->RasterizerDensity;
    bd->InvDensity = (density > 0.0f) ? 1.0f / density : 1.0f;

    // 光栅化高度 = 布局尺寸 * DPI密度 * ExtraSizeScale（单位：设备像素）
    const float rasterHeight = baked->Size * density * src->ExtraSizeScale;
    const int lfHeight = -(int)IM_ROUND(rasterHeight);

    bd->Hdc = CreateCompatibleDC(NULL);
    if (bd->Hdc == NULL)
        return false;

    LOGFONTW lf = {};
    lf.lfHeight = lfHeight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;
    CopyFaceName(lf.lfFaceName, LF_FACESIZE, sd->FaceName);
    bd->Font = CreateFontIndirectW(&lf);
    if (bd->Font == NULL)
    {
        DeleteDC(bd->Hdc);
        bd->Hdc = NULL;
        return false;
    }
    SelectObject(bd->Hdc, bd->Font);

    // 首源（非 MergeMode）负责写入字体级 Ascent/Descent（布局单位）
    if (src->MergeMode == false)
    {
        TEXTMETRICW tm = {};
        if (GetTextMetricsW(bd->Hdc, &tm))
        {
            baked->Ascent = (float)tm.tmAscent * bd->InvDensity;
            baked->Descent = (float)tm.tmDescent * bd->InvDensity;
        }
    }

    return true;
}

static void ImGui_Gdi_FontBakedDestroy(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* loader_data_for_baked_src)
{
    IM_UNUSED(atlas);
    IM_UNUSED(src);
    IM_UNUSED(baked);
    GdiFontBakedSrcData* bd = (GdiFontBakedSrcData*)loader_data_for_baked_src;
    if (bd->Hdc != NULL)
    {
        SelectObject(bd->Hdc, GetStockObject(SYSTEM_FONT));
        DeleteDC(bd->Hdc);
    }
    if (bd->Font != NULL)
        DeleteObject(bd->Font);
    memset(bd, 0, sizeof(*bd));
}


// ----------------------------------------------------------------------------
// FontBakedLoadGlyph
// ----------------------------------------------------------------------------
static bool ImGui_Gdi_FontBakedLoadGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* loader_data_for_baked_src, int glyph_index, ImFontGlyph* out_glyph, float* out_advance_x)
{
    IM_UNUSED(src);
    GdiFontBakedSrcData* bd = (GdiFontBakedSrcData*)loader_data_for_baked_src;
    if (bd == NULL || bd->Hdc == NULL)
        return false;

    GLYPHMETRICS gm;
    memset(&gm, 0, sizeof(gm));

    // 新字体接口传入的是 glyph index，必须带 GGO_GLYPH_INDEX 让 GDI 按字形索引取图。
    const UINT ggoFlags = GGO_GRAY8_BITMAP | GGO_GLYPH_INDEX;

    // 第一次调用（缓冲为 NULL）拿到所需字节数与度量信息
    DWORD bufSize = GetGlyphOutlineW(bd->Hdc, (UINT)glyph_index, ggoFlags, &gm, 0, NULL, &g_matIdentity);
    if (bufSize == GDI_ERROR)
        return false; // 该字体源不含此字形

    const float invDensity = bd->InvDensity;
    const int w = (int)gm.gmBlackBoxX;
    const int h = (int)gm.gmBlackBoxY;

    // 只加载 advance（布局用），不打包位图
    if (out_advance_x != NULL)
    {
        IM_ASSERT(out_glyph == NULL);
        *out_advance_x = (float)gm.gmCellIncX * invDensity;
        return true;
    }

    out_glyph->AdvanceX = (float)gm.gmCellIncX * invDensity;
    out_glyph->X0 = (float)gm.gmptGlyphOrigin.x * invDensity;
    out_glyph->Y0 = baked->Ascent - (float)gm.gmptGlyphOrigin.y * invDensity;
    out_glyph->X1 = out_glyph->X0 + (float)w * invDensity;
    out_glyph->Y1 = out_glyph->Y0 + (float)h * invDensity;

    // 无可见像素（如空格）
    if (w <= 0 || h <= 0)
    {
        out_glyph->Visible = false;
        return true;
    }

    // 先打包进图集（纹理不够时核心会自动增长/新建，即多图集）。
    // 这一步可能触发纹理增长与重排，进而重入加载其它字形；因此必须在其之后
    // 再申请/填充临时缓冲，否则缓冲指针会因重排期间的重入而失效（崩溃根源）。
    ImFontAtlasRectId packId = ImFontAtlasPackAddRect(atlas, w, h);
    if (packId == ImFontAtlasRectId_Invalid)
        return false;
    ImTextureRect* r = ImFontAtlasPackGetRect(atlas, packId);

    // 渲染灰度位图到临时缓冲（GDI 每行 DWORD 对齐）
    ImFontAtlasBuilder* builder = atlas->Builder;
    builder->TempBuffer.resize(bufSize);
    unsigned char* buf = builder->TempBuffer.Data;
    if (buf == NULL)
        return false;
    if (GetGlyphOutlineW(bd->Hdc, (UINT)glyph_index, ggoFlags, &gm, bufSize, buf, &g_matIdentity) == GDI_ERROR)
        return false;

    // GDI 返回 0..64（65 级灰度），就地放大到 0..255；行间保持 DWORD 对齐，
    // 以 srcStride 作为 pitch 交给核心（核心只读每行 w 字节，忽略 padding）。
    const int srcStride = (w + 3) & ~3;
    for (int y = 0; y < h; y++)
    {
        unsigned char* row = buf + y * srcStride;
        for (int x = 0; x < w; x++)
            row[x] = (unsigned char)((row[x] * 255) / 64);
    }

    out_glyph->Visible = true;
    out_glyph->PackId = packId;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out_glyph, r, buf, ImTextureFormat_Alpha8, srcStride);
    return true;
}

// ----------------------------------------------------------------------------
// 对外接口
// ----------------------------------------------------------------------------
const ImFontLoader* ImGui_GetGdiFontLoader(void)
{
    static ImFontLoader loader;
    static bool initialized = false;
    if (!initialized)
    {
        initialized = true;
        memset(&loader, 0, sizeof(loader));
        loader.Name = "gdi";
        loader.LoaderInit = ImGui_Gdi_LoaderInit;
        loader.LoaderShutdown = ImGui_Gdi_LoaderShutdown;
        loader.FontSrcInit = ImGui_Gdi_FontSrcInit;
        loader.FontSrcDestroy = ImGui_Gdi_FontSrcDestroy;
        loader.FontSrcGetGlyphIndexFromCodepoint = ImGui_Gdi_FontSrcGetGlyphIndexFromCodepoint;
        loader.FontSrcContainsGlyph = ImGui_Gdi_FontSrcContainsGlyph;
        loader.FontBakedInit = ImGui_Gdi_FontBakedInit;
        loader.FontBakedDestroy = ImGui_Gdi_FontBakedDestroy;
        loader.FontBakedLoadGlyph = ImGui_Gdi_FontBakedLoadGlyph;
        loader.FontBakedSrcLoaderDataSize = sizeof(GdiFontBakedSrcData);
    }
    return &loader;
}
