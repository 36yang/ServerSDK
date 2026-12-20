/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:21:03 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:21:03 
 */
#ifndef _JX_NetPackageMemPoolManager_H_
#define _JX_NetPackageMemPoolManager_H_

#include <cstdint>
#include <vector>
#include <assert.h>
#include <thread>


namespace JXNet
{

	class MemDataObj
	{
	public:
		MemDataObj(char* pMemPtr, unsigned int len, unsigned int id) : memPtr(pMemPtr)
			, dataLen(len)
			, poolId(id)
		{

		}

		~MemDataObj()
		{

		}

		char* memPtr = nullptr;
		unsigned int dataLen = 0;
		unsigned int poolId = 0;
	};

	class MemDataObjPool
	{
	public:

		MemDataObjPool(std::uint32_t dataSize, int poolMemObjNum, unsigned int poolId)
			: mPoolObjSize(dataSize)
			, mPoolMemObjNum(poolMemObjNum)
			, mPoolId(poolId)
		{
		
			mTotalMemLen = dataSize * poolMemObjNum;
			mSystemMemPtr = (char*)std::malloc(mTotalMemLen);
			while (!mSystemMemPtr) {
				mSystemMemPtr = (char*)std::malloc(mTotalMemLen);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				printf("Warn: memory not enough, try malloc memory again!");
			}

			mAllDataObjVec.reserve(mPoolMemObjNum);
			for (size_t i = 0; i < mPoolMemObjNum; i++)
			{
				char* memStart = mSystemMemPtr + i * mPoolObjSize;
				mAllDataObjVec.emplace_back(memStart, mPoolObjSize, mPoolId);
			}

		}

		//手动释放内存，不能析构中调用，否则vector容器扩容会自动触发析构
		void destroy()
		{
			if (mSystemMemPtr) {
				free(mSystemMemPtr);
				mSystemMemPtr = nullptr;
			}
		}


		~MemDataObjPool()
		{
			
		}

		MemDataObj& getMemDataObj()
		{
			MemDataObj& obj = mAllDataObjVec.back();
			mAllDataObjVec.pop_back();
			return obj;
		}

		//归还到池中复用
		void freeMemDataObj(MemDataObj& obj)
		{
			assert(obj.memPtr >= mSystemMemPtr && (obj.memPtr < mSystemMemPtr + mTotalMemLen) && "error: The MemDataObj is not belog to pool!");
			mAllDataObjVec.push_back(obj);
		}


		//是否已经全部分配完了，无法继续分配
		bool isEmpty()
		{
			return mAllDataObjVec.empty();
		}
		//是否已经全部释放，可以释放池的内存
		bool isFull()
		{
			return mAllDataObjVec.size() == mPoolMemObjNum;
		}


		//当前池已经分配的对象还没有释放的数量
		size_t getRemainObjNum() { return mAllDataObjVec.size(); }
		//当前池已经分配出去的对象数量(包含已经释放的)
		std::uint32_t getAlloctedNum() { return mPoolMemObjNum - mAllDataObjVec.size(); }
		//当前池可容纳的最多对象数量
		std::uint32_t getMaxObjectNum() { return mPoolMemObjNum; }


	protected:
		char* mSystemMemPtr;  //内存地址
		size_t mTotalMemLen;
		unsigned int mPoolId = 0;
		int mPoolObjSize = 128;
		int mPoolMemObjNum = 1000;
		std::vector<MemDataObj> mAllDataObjVec;

	};


	
	class NetPackageMemPoolManager
	{
	public:

		NetPackageMemPoolManager()
		{
		
		}
		virtual ~NetPackageMemPoolManager()
		{
	
			for (size_t i = 0; i < mMemObjectPools128.size(); i++)
			{
				if (mMemObjectPools128[i].isFull())
					mMemObjectPools128.at(i).destroy();
				else
					assert(mMemObjectPools128.at(i).isFull() && "error: memory leak detected!"); //还有内存没有归还到内存池发生泄露
			}
			for (size_t i = 0; i < mMemObjectPools256.size(); i++)
			{
				if (mMemObjectPools256[i].isFull())
					mMemObjectPools256.at(i).destroy();
				else
					assert(mMemObjectPools256.at(i).isFull() && "error: memory leak detected!"); //还有内存没有归还到内存池发生泄露
			}
			for (size_t i = 0; i < mMemObjectPools512.size(); i++)
			{
				if (mMemObjectPools512[i].isFull())
					mMemObjectPools512.at(i).destroy();
				else
					assert(mMemObjectPools512.at(i).isFull() && "error: memory leak detected!"); //还有内存没有归还到内存池发生泄露
			}
			for (size_t i = 0; i < mMemObjectPools1024.size(); i++)
			{
				if (mMemObjectPools1024[i].isFull())
					mMemObjectPools1024.at(i).destroy();
				else
					assert(mMemObjectPools1024.at(i).isFull() && "error: memory leak detected!"); //还有内存没有归还到内存池发生泄露
			}
			for (size_t i = 0; i < mMemObjectPools1400.size(); i++)
			{
				if (mMemObjectPools1400[i].isFull())
					mMemObjectPools1400.at(i).destroy();
				else
					assert(mMemObjectPools1400.at(i).isFull() && "error: memory leak detected!"); //还有内存没有归还到内存池发生泄露
			}
		}

		//目前只支持1400字节以及一下的内存块分配
		MemDataObj& allocMemDataObj(int objSize)
		{
			assert(objSize <= 1400 && "error: only support allocMemDataObj size samll than 1400 byte!");
			if (objSize <= 128)
			{
				for (int i = mMemObjectPools128.size() - 1; i > -1; i--)
				{ 
					if (!mMemObjectPools128.at(i).isEmpty())
					{
						return mMemObjectPools128.at(i).getMemDataObj();
					}
				}
				unsigned int poolId = mMemObjectPools128.size();
				mMemObjectPools128.emplace_back(128, 1000 * (poolId + 1), poolId);
				return mMemObjectPools128.back().getMemDataObj();
			}
			else if (objSize <= 256)
			{
				for (int i = mMemObjectPools256.size() - 1; i > -1; i--)
				{
					if (!mMemObjectPools256.at(i).isEmpty())
					{
						return mMemObjectPools256.at(i).getMemDataObj();
					}
				}
				unsigned int poolId = mMemObjectPools256.size();
				mMemObjectPools256.emplace_back(256, 1000 * (poolId + 1), poolId);
				return mMemObjectPools256.back().getMemDataObj();
			}
			else if (objSize <= 512)
			{
				for (int i = mMemObjectPools512.size() - 1; i > -1; i--)
				{
					if (!mMemObjectPools512.at(i).isEmpty())
					{
						return mMemObjectPools512.at(i).getMemDataObj();
					}
				}
				unsigned int poolId = mMemObjectPools512.size();
				mMemObjectPools512.emplace_back(512, 1000 * (poolId + 1), poolId);
				return mMemObjectPools512.back().getMemDataObj();
			}
			else if (objSize <= 1024)
			{
				for (int i = mMemObjectPools1024.size() - 1; i > -1; i--)
				{
					if (!mMemObjectPools1024.at(i).isEmpty())
					{
						return mMemObjectPools1024.at(i).getMemDataObj();
					}
				}
				unsigned int poolId = mMemObjectPools1024.size();
				mMemObjectPools1024.emplace_back(1024, 1000 * (poolId + 1), poolId);
				return mMemObjectPools1024.back().getMemDataObj();
			}
			else if (objSize <= 1400)
			{
				for (int i = mMemObjectPools1400.size() - 1; i > -1; i--)
				{
					if (!mMemObjectPools1400.at(i).isEmpty())
					{
						return mMemObjectPools1400.at(i).getMemDataObj();
					}
				}
				unsigned int poolId = mMemObjectPools1400.size();
				mMemObjectPools1400.emplace_back(1400, 1000 * (poolId + 1), poolId);
				return mMemObjectPools1400.back().getMemDataObj();
			}
			else
			{
				assert("error: not support size!");
			}
		}


		void freeMemDataObj(MemDataObj& pObject)
		{
			if (pObject.dataLen <= 128)
			{
				mMemObjectPools128.at(pObject.poolId).freeMemDataObj(pObject);
			}
			else if (pObject.dataLen <= 256)
			{
				mMemObjectPools256.at(pObject.poolId).freeMemDataObj(pObject);
			}
			else if (pObject.dataLen <= 512)
			{
				mMemObjectPools512.at(pObject.poolId).freeMemDataObj(pObject);
			}
			else if (pObject.dataLen <= 1024)
			{
				mMemObjectPools1024.at(pObject.poolId).freeMemDataObj(pObject);
			}
			else if (pObject.dataLen <= 1400)
			{
				mMemObjectPools1400.at(pObject.poolId).freeMemDataObj(pObject);
			}
		}


		std::vector<MemDataObjPool*> getAllObjectPools()
		{
		}

		void getStats(std::string& desStr)
		{
			
		}

	protected:
		std::vector<MemDataObjPool> mMemObjectPools128; //128字节固定块大小的内存池
		std::vector<MemDataObjPool> mMemObjectPools256; //256字节固定块大小的内存池
		std::vector<MemDataObjPool> mMemObjectPools512; //512字节固定块大小的内存池
		std::vector<MemDataObjPool> mMemObjectPools1024; //512字节固定块大小的内存池
		std::vector<MemDataObjPool> mMemObjectPools1400; //1400字节固定块大小的内存池


	};



}

#endif

