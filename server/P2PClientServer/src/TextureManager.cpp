/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:20:49
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:20:49
 */

//#include <cerrno>


#include "TextureManager.h"
#include "TaskManager.h"
//#include "imgui/backends/imgui_impl_opengl3_loader.h"
#include <iostream>
#include <filesystem>
#include <cstring>
#include <vector>
namespace fs = std::filesystem;

#ifdef HAS_LUA
#include <lua.hpp>
#endif //  HAS_LUA

#include <combaseapi.h>  //COM组件用WIC加载png jpg等图片解码
#include <wincodec.h>  //win系统图片解码
#include <wrl.h>	//win系统图片解码
#include <d3d9.h>	//DirectX9 纹理创建

#pragma comment(lib, "windowscodecs.lib") //图片解码
using namespace Microsoft::WRL;

extern std::wstring Utf8ToWstr(const char* utf8Str); //main.cpp


#ifdef HAS_LUA
extern "C"
{
	// ==== Lua __gc 回调：Lua回收userdata时执行 ====
	static int texture_gc(lua_State* L)
	{
		// 取出userdata里存的指针
		JXEngine::TextureInfo** p = (JXEngine::TextureInfo**)lua_touserdata(L, 1);
		if (*p)
		{
			JXEngine::TextureInfo* pTex = *p;
			//delete* p;
			//*p = nullptr;
			JXEngine::TexturetManager::getInstance()->releaseTexture(pTex);
		}
		return 0;
	}
	static int TextureInfo_isTileTexutre(lua_State* L)
	{
		// 取出userdata里存的指针
		JXEngine::TextureInfo** p = (JXEngine::TextureInfo**)lua_touserdata(L, 1);
		if (*p)
		{
			JXEngine::TextureInfo* pTex = *p;
			bool val = pTex->isTileTexutre();
			lua_pushboolean(L, (int)val);
			return 1;
		}
		else
		{
			assert(false && "Error: type error, not a TextureInfo userdata!");
		}
		lua_pushnil(L);
		return 1;
	}

	static int TextureInfo_isBatchTex(lua_State* L)
	{
		// 取出userdata里存的指针
		JXEngine::TextureInfo** p = (JXEngine::TextureInfo**)lua_touserdata(L, 1);
		if (*p)
		{
			JXEngine::TextureInfo* pTex = *p;
			lua_pushboolean(L, (int)pTex->isBatchTex);
			return 1;
		}
		else
		{
			assert(false && "Error: type error, not a TextureInfo userdata!");
		}
		lua_pushnil(L);
		return 1;
	}

	
	static int TextureInfo_getTexInfo(lua_State* L)
	{
		// 取出userdata里存的指针
		JXEngine::TextureInfo** p = (JXEngine::TextureInfo**)lua_touserdata(L, 1);
		if (*p)
		{
			JXEngine::TextureInfo* pTex = *p;
			lua_pushinteger(L, pTex->texW);
			lua_pushinteger(L, pTex->texH);
			lua_pushnumber(L, (lua_Number)pTex->texId);
			return 3;
		}
		else
		{
			assert(false && "Error: type error, not a TextureInfo userdata!");
		}
		lua_pushnil(L);
		return 1;
	}


#//导出给luajit的ffi调用的c函数
	//CIMGUI_API ImTextureRef_c TextureInfo_getTexRef(JXEngine::TextureInfo** pTex)
	//{
	//	JXEngine::TextureInfo* tex = *pTex;
	//	ImTextureRef_c texRef;
	//	texRef._TexData = nullptr;
	//	texRef._TexID = tex->texId;
	//	return texRef;
	//}



	static int TextureManager_loadTexture(lua_State* L)
	{
		const char* texName = luaL_checkstring(L, 1);
		if (texName == nullptr) {
			lua_pushnil(L);
			return 1;
		}
		
		JXEngine::TextureInfo* pTex = JXEngine::TexturetManager::getInstance()->loadTexture(texName);
		if (pTex == nullptr) {
			lua_pushnil(L);
			return 1;
		}

		lua_pushboolean(L, (int)true);
		return 1;
	}

	static int TextureManager_getTexture(lua_State* L)
	{
		const char* texName = luaL_checkstring(L, 1);
		
		JXEngine::TextureInfo* pTex = JXEngine::TexturetManager::getInstance()->getTexutre(texName);
		if (pTex == nullptr)
		{
			lua_pushnil(L);  //返回空
			return 1; 
  		}
		
		// 2. 在Lua栈分配userdata，大小为指针
		JXEngine::TextureInfo** ud = (JXEngine::TextureInfo**)lua_newuserdata(L, sizeof(JXEngine::TextureInfo*));
		*ud = pTex;

		// 3. 创建/获取元表，绑定__gc
		luaL_getmetatable(L, "TextureInfoMt");
		if (lua_isnil(L, -1))
		{
			lua_pop(L, 1);
			luaL_newmetatable(L, "TextureInfoMt");
			lua_pushcfunction(L, texture_gc);
			lua_setfield(L, -2, "__gc");
			lua_pushcfunction(L, TextureInfo_isTileTexutre);
			lua_setfield(L, -2, "isTileTexutre");
			lua_pushcfunction(L, TextureInfo_isBatchTex);
			lua_setfield(L, -2, "isBatchTex");
			lua_pushcfunction(L, TextureInfo_getTexInfo);
			lua_setfield(L, -2, "getTexInfo");

			// 可选：添加__index，放成员函数
			lua_pushvalue(L, -1);
			lua_setfield(L, -2, "__index");
		}
		lua_setmetatable(L, -2); // 把元表绑定到userdata

		return 1; // 返回userdata到Lua栈
	}



}

#endif //  HAS_LUA

namespace JXEngine
{
	TexturetManager* TexturetManager::mInstance = nullptr;

	TexturetManager::TexturetManager()
	{

	}

	TexturetManager::~TexturetManager()
	{
		for (std::unordered_map<std::string, TextureInfo*>::iterator itr = mTextures.begin(); itr != mTextures.end();)
		{
			delete itr->second;
		}
		mTextures.clear();
	}



	TexturetManager* TexturetManager::getInstance()
	{
		if (mInstance == NULL)
		{
			mInstance = new TexturetManager();
		}
		return mInstance;
	}

	void TexturetManager::exportLibrary(void* luaState)
	{
#ifdef HAS_LUA
		lua_State* L = (lua_State*)luaState;
		
		lua_newtable(L);
		lua_pushcfunction(L, TextureManager_loadTexture);
		lua_setfield(L, -2, "loadTexture");
		lua_pushcfunction(L, TextureManager_getTexture);
		lua_setfield(L, -2, "getTexture");
		lua_setglobal(L, "TextureManager");
	
		//lua_pushcfunction(L, getTexture); // 将C函数压栈
		//lua_setglobal(L, "getTexture");    // 弹出栈顶，赋值给全局变量

#endif //  HAS_LUA

	}


	void TexturetManager::update(float dtime)
	{
		
		
	}


	// WIC 加载 PNG / JPG / BMP，输出 RGBA 像素buffer + w / h
	// return true成功，pixels需要外部delete[]释放
	static bool WicLoadImage(const char* filePath, int* outW, int* outH, std::vector<uint8_t>&outRgbaPixels)
	{
		ComPtr<IWICImagingFactory> wicFactory;
		HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
		if (FAILED(hr)) return false;

		std::wstring wpath = Utf8ToWstr(filePath);
		ComPtr<IWICBitmapDecoder> decoder;
		hr = wicFactory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
		if (FAILED(hr)) return false;

		ComPtr<IWICBitmapFrameDecode> frame;
		hr = decoder->GetFrame(0, &frame);
		if (FAILED(hr)) return false;

		hr = frame->GetSize((UINT*)outW, (UINT*)outH);
		if (FAILED(hr)) return false;

		// 转成 32bpp BGRA
		ComPtr<IWICFormatConverter> converter;
		hr = wicFactory->CreateFormatConverter(&converter);
		if (FAILED(hr)) return false;

		hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeMedianCut);
		if (FAILED(hr)) return false;

		UINT w = (UINT)*outW;
		UINT h = (UINT)*outH;
		UINT stride = w * 4;
		UINT bufSize = stride * h;
		outRgbaPixels.resize(bufSize);

		hr = converter->CopyPixels(nullptr, stride, bufSize, outRgbaPixels.data());
		if (FAILED(hr)) return false;

		// BGRA -> RGBA 通道互换（OpenGL 直接使用；DX9 分支再换回 BGRA）
		uint8_t* p = outRgbaPixels.data();
		for (UINT i = 0; i < bufSize; i += 4)
		{
			uint8_t b = p[i + 0];
			uint8_t g = p[i + 1];
			uint8_t r = p[i + 2];
			uint8_t a = p[i + 3];
			p[i + 0] = r;
			p[i + 1] = g;
			p[i + 2] = b;
			p[i + 3] = a;
		}
		return true;
	}

	TextureInfo* TexturetManager::loadTexture(const char* texFileName)
	{
#ifdef GLAPI
		std::unordered_map<std::string, TextureInfo*>::iterator itrRes = mTextures.find(texFileName);
		if (itrRes != mTextures.end())
			return itrRes->second;	//已经存在同名

		std::string texFilePath;
		if (!mTextureDir.empty())
			texFilePath = mTextureDir.append(texFileName);
		else
			texFilePath = texFileName;

		int texW = 0; int texH = 0;  std::vector<uint8_t> rgbaData;

		if (!WicLoadImage(texFilePath.c_str(), &texW, &texH, rgbaData))
			return nullptr;

		GLuint tex = 0;
		glGenTextures(1, &tex);
		glBindTexture(GL_TEXTURE_2D, tex);

		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, texW, texH, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgbaData.data());
		glBindTexture(GL_TEXTURE_2D, 0);

	
		TextureInfo* texInfo = new TextureInfo();
		mTextures.insert(std::make_pair(texFileName, texInfo));
		texInfo->texName = texFileName;
		texInfo->texId = tex;
		texInfo->texW = texW;
		texInfo->texH = texH;
		return texInfo;
#else

		std::unordered_map<std::string, TextureInfo*>::iterator itrRes = mTextures.find(texFileName);
		if (itrRes != mTextures.end())
			return itrRes->second;	//已经存在同名

		if (mD3DDevice == nullptr)
			return nullptr;

		std::string texFilePath;
		if (!mTextureDir.empty())
			texFilePath = mTextureDir + texFileName;
		else
			texFilePath = texFileName;

		int texW = 0; int texH = 0;
		std::vector<uint8_t> rgbaData;

		if (!WicLoadImage(texFilePath.c_str(), &texW, &texH, rgbaData))
			return nullptr;

		// DX9 本身不支持解码 png/jpg，这里先用 WIC 解码成 RGBA，
		// 再换成 D3DFMT_A8R8G8B8 需要的 B,G,R,A 内存字节序后上传显存。
		for (size_t i = 0; i < rgbaData.size(); i += 4)
		{
			uint8_t r = rgbaData[i + 0];
			rgbaData[i + 0] = rgbaData[i + 2];
			rgbaData[i + 2] = r;
		}

		LPDIRECT3DTEXTURE9 tex = nullptr;
		HRESULT hr = mD3DDevice->CreateTexture((UINT)texW, (UINT)texH, 1, 0,
			D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr);
		if (FAILED(hr) || tex == nullptr)
			return nullptr;

		D3DLOCKED_RECT locked = {};
		hr = tex->LockRect(0, &locked, nullptr, 0);
		if (FAILED(hr))
		{
			tex->Release();
			return nullptr;
		}

		const size_t rowBytes = (size_t)texW * 4;
		for (int y = 0; y < texH; ++y)
		{
			memcpy((uint8_t*)locked.pBits + (size_t)y * locked.Pitch,
				rgbaData.data() + (size_t)y * rowBytes, rowBytes);
		}
		tex->UnlockRect(0);

		TextureInfo* texInfo = new TextureInfo();
		mTextures.insert(std::make_pair(texFileName, texInfo));
		texInfo->texName = texFileName;
		texInfo->texId = reinterpret_cast<uint64_t>(tex);
		texInfo->texW = texW;
		texInfo->texH = texH;
		return texInfo;

#endif // GLAPI
	}


	void TexturetManager::loadBatchTexture(const char* jsonFile)
	{
	}





	const std::string& TexturetManager::getTextureGroup()
	{
		return mTextureDir;
	}

	void TexturetManager::setTexutreGroup(const std::string& path)
	{
		mTextureDir = path;
	}

	void TexturetManager::setD3DDevice(IDirect3DDevice9* device)
	{
		mD3DDevice = device;
	}

	TextureInfo* TexturetManager::getTexutre(const char* texName)
	{
		std::unordered_map<std::string, TextureInfo*>::iterator itRes = mTextures.find(texName);
		if (itRes == mTextures.end())
			return nullptr;

		TextureInfo* pTex = itRes->second;
		//增加引用计数防止被释放
		if (pTex->isTileTexutre()) {
			static_cast<JXEngine::TileTextureInfo*>(pTex)->mBatchTexInfo->useCount++;
		}
		
		pTex->useCount++;

		return pTex;
	}

	void TexturetManager::releaseTexture(TextureInfo* pTex)
	{
		if (!pTex)
			return;

		//减少引用计数当引用到0的时候才析构
		if (pTex->isTileTexutre())
		{
			if (pTex->useCount > 0)
				pTex->useCount--;  //tileTex引用到0 不用析构随BatchTex析构的时候一起析构
			JXEngine::TileTextureInfo* tileTex = static_cast<JXEngine::TileTextureInfo*>(pTex);
			TextureInfo* batchTex = tileTex->mBatchTexInfo;
			if (tileTex && batchTex->useCount > 0) {
				batchTex->useCount--;
			}
			if (batchTex->useCount == 0)
			{
				for (std::unordered_map<std::string, TextureInfo*>::iterator itr = mTextures.begin(); itr != mTextures.end(); )
				{
					if (itr->second->isTileTexutre())
					{
						TileTextureInfo* pTempTileTex = static_cast<TileTextureInfo*>(itr->second);
						if (pTempTileTex->mBatchTexInfo == batchTex)
						{
							assert(pTempTileTex->useCount == 0 && "error: release tex that in use!");
							itr = mTextures.erase(itr);
							delete pTempTileTex;
						}
						else
						{
							itr++;
						}
					}
					else
					{
						itr++;
					}
				}
				tileTex = nullptr; //上面for循环中已经删除了
				std::unordered_map<std::string, TextureInfo*>::iterator itRes = mTextures.find(batchTex->texName);
				if (itRes != mTextures.end()) {
					mTextures.erase(itRes);
				}
				delete batchTex;
				batchTex = nullptr;

			}

		}
		else {
			if (pTex->useCount > 0)
				pTex->useCount--;
			if (pTex->useCount == 0)
			{
				std::unordered_map<std::string, TextureInfo*>::iterator itRes = mTextures.find(pTex->texName);
				if (itRes != mTextures.end()){
					mTextures.erase(itRes);
				}
				delete pTex;
				pTex = nullptr;
			}
		}

	}

	void TexturetManager::releaseUnUsedTexture()
	{
		for (std::unordered_map<std::string, TextureInfo*>::iterator itr = mTextures.begin(); itr != mTextures.end();)
		{
			TextureInfo* pTex = itr->second;
			if (!pTex->isTileTexutre() && pTex->useCount == 0)
			{
				if (pTex->isBatchTex)
				{
					for (std::unordered_map<std::string, TextureInfo*>::iterator jtr = mTextures.begin(); jtr != mTextures.end(); )
					{
						if (jtr->second->isTileTexutre())
						{
							TileTextureInfo* pTempTileTex = static_cast<TileTextureInfo*>(jtr->second);
							if (pTempTileTex->mBatchTexInfo == pTex)
							{
								assert(pTempTileTex->useCount == 0 && "error: release tex that in use!");
								jtr = mTextures.erase(jtr);
								delete pTempTileTex;
							}
							else
							{
								jtr++;
							}
						}
						else
						{
							jtr++;
						}
					}
				
					std::unordered_map<std::string, TextureInfo*>::iterator itRes = mTextures.find(pTex->texName);
					if (itRes != mTextures.end()) {
						mTextures.erase(itRes);
					}
					delete pTex;
					pTex = nullptr;

					itr = mTextures.begin();
				}
				else {
					itr = mTextures.erase(itr);
					delete pTex;
				}

			}
			else {
				itr++;
			}
		}
		mTextures.clear();
	}

	TextureInfo::~TextureInfo()
	{
#ifdef GLAPI
		GLuint tex = (GLuint)texId;
		if (tex > 0)
			glDeleteTextures(1, &tex);
		texId = 0;
#else
		if (texId != 0)
		{
			LPDIRECT3DTEXTURE9 tex = reinterpret_cast<LPDIRECT3DTEXTURE9>((uintptr_t)texId);
			if (tex != nullptr)
				tex->Release();
			texId = 0;
		}
#endif // GLAPI



	}

	TileTextureInfo::~TileTextureInfo()
	{
		mBatchTexInfo = nullptr;
		texId = 0; //防止batchTex被析构
	}

} //namespace JXEngie





