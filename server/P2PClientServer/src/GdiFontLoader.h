/*
 * @Author: Yangchuang
 * @Date: 2026-09-04
 *
 * 基于 Windows 自带 GDI (GetGlyphOutline) 的字体光栅化后端。
 *
 * Dear ImGui 1.92+ 引入了全新的字体系统：
 *   - ImFontLoader : 自定义字体后端接口（替代老的 ImFontBuilderIO）
 *   - 多图集       : 一个 atlas 可以动态创建多张纹理 (ImTextureData)
 *   - 按需加载     : 中文字符等不再是预加载全部字形，而是首次用到时才光栅化并打包进图集
 *
 * 本文件提供 ImGui_GetGdiFontLoader()，返回一个使用 GDI 渲染字形的 ImFontLoader。
 * 用法（在 AddFont*** 之前调用一次即可）：
 *     io.Fonts->SetFontLoader(ImGui_GetGdiFontLoader());
 *     ImFont* font = io.Fonts->AddFontFromFileTTF("c:\\Windows\\Fonts\\msyh.ttc", 16.0f);
 *
 * 注意：多图集管理和按需生成字体纹理已经由 imgui 核心 + OpenGL3 后端（
 * ImGuiBackendFlags_RendererHasTextures）自动完成，这里只需要负责“把单个字形
 * 画成灰度位图并交给核心打包”这一件事。
 */
#pragma once

struct ImFontLoader;

#ifdef __cplusplus
extern "C" {
#endif

// 返回 Windows GDI 字体加载器（静态单例，可直接传给 SetFontLoader）。
const ImFontLoader* ImGui_GetGdiFontLoader(void);

#ifdef __cplusplus
}
#endif
