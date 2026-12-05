/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:20:54 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:20:54 
 */

#ifndef __TexturetManager_h_
#define __TexturetManager_h_

#include <string>
#include <unordered_map>
#include <cstdint>

struct IDirect3DDevice9;

namespace JXEngine
{
	
	class TextureInfo
	{
	public:
		TextureInfo()
		{
		}
		virtual ~TextureInfo();
		
	
		virtual bool isTileTexutre() { return false; }

	public:
		uint64_t texId{ 0 };
		uint32_t useCount{ 0 };
		int texW{ 0 };
		int texH{ 0 };
		std::string texName;
		bool isBatchTex { false};  //当是图集的时候这里是true
	};

	class TileTextureInfo : public TextureInfo
	{
	public:
		TileTextureInfo(TextureInfo* batchTex) : mBatchTexInfo(batchTex)
		{
			
		}
		~TileTextureInfo();

		bool isTileTexutre() override { return true; }

	public:
		TextureInfo* mBatchTexInfo{ nullptr };
		float uv0[2]{ 0.0f, 0.0f};
		float uv1[2]{ 0.0f, 0.0f };
		bool rotate{false};

	};


	class TexturetManager
	{

	public:
		//必须是虚函数，否则子类不能正确析构
		virtual ~TexturetManager();
		static TexturetManager* getInstance();

		void exportLibrary(void* luaState);

		void update(float dtime);
		
		//加载单张纹理
		TextureInfo* loadTexture(const char* texFileName);
		//加载图集
		void loadBatchTexture(const char* jsonFile);


		
		const std::string& getTextureGroup();
		void setTexutreGroup(const std::string& path);

		// DirectX9 渲染设备，创建纹理前必须先设置
		void setD3DDevice(IDirect3DDevice9* device);
		
		TextureInfo* getTexutre(const char* texName);
		void releaseTexture(TextureInfo* pTex);

		//释放所有未使用的纹理
		void releaseUnUsedTexture();


	private:
		TexturetManager();
		//唯一实例
		static TexturetManager* mInstance;

		std::string mTextureDir;
		std::unordered_map<std::string, TextureInfo*> mTextures;
		IDirect3DDevice9* mD3DDevice{ nullptr };


	};




}




#endif // #ifndef __LuaScriptManager_h_
