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
#include <mutex>


namespace JXNet
{
	static const int MemPoolSize = 1024 * 1024;   //1M每个内存池的大小，降低单块被长生命周期对象占用时的浪费及多进程启动内存
	#define PTR_HEAD_SIZE 8  //8字节指针头 // offset|size|...


	class MemDataObjPool
	{
	public:

		MemDataObjPool(char* poolPtr)		
		{
			mSystemMemPtr = poolPtr;
			mAllocPtrNum = 0;
			mTotalMemLen = MemPoolSize;
			mCurMemPtr = mSystemMemPtr + sizeof(MemDataObjPool);
			mHasMemSize = mTotalMemLen - sizeof(MemDataObjPool);
		}


		~MemDataObjPool()
		{
			
		}

		char* allocPtr(unsigned int size)
		{
			//int modnum = size % 8;
			//size = size + 8 - modnum;

			size = (size + 7) & (~7);  //这里size不能是负数，向上对齐到8字节

			assert( size + PTR_HEAD_SIZE <= mHasMemSize && "error: MemDataObjPool allocPtr failed, mem not enough!");
			assert(mCurMemPtr > mSystemMemPtr && "error: MemDataObjPool allocPtr unknown error!");

			unsigned long long offset = mCurMemPtr - mSystemMemPtr;
			unsigned long long ptrHead = (offset << 32) | size;
			//*(long long*)mCurMemPtr = ptrHead;
			std::memcpy(mCurMemPtr, &ptrHead, sizeof(ptrHead));

			char* resPtr = mCurMemPtr + PTR_HEAD_SIZE;

			mCurMemPtr =  resPtr + size;

			mHasMemSize = mHasMemSize - PTR_HEAD_SIZE - size;

			mAllocPtrNum++;

			return resPtr;
		}

		void freePtr(char* ptr)
		{
			assert(ptr >= mSystemMemPtr && (ptr < mSystemMemPtr + mTotalMemLen) && "error: The MemDataObj is not belog to pool!");
			
			//char* realPtr = ptr - PTR_HEAD_SIZE;

			//unsigned long long ptrHead;
			//std::memcpy(&ptrHead, realPtr, sizeof(ptrHead));

			//unsigned long long offset = (ptrHead >> 32);  // &0xFFFFFFFFULL;
			//unsigned int size = static_cast<unsigned int>(ptrHead & 0xFFFFFFFFULL);

			//char* systemPtr = realPtr - offset;

			mAllocPtrNum--;
		}
	
		//复用内存池
		void reUsePool()
		{
			assert(mAllocPtrNum == 0 && "error: reUsePool failed!");
			
			mAllocPtrNum = 0;
			mCurMemPtr = mSystemMemPtr + sizeof(MemDataObjPool);
			mHasMemSize = mTotalMemLen - sizeof(MemDataObjPool);
		}



		//是否还有剩余内存可以分配指定大小
		bool hasFreeMem( unsigned int size)
		{
			size = (size + 7) & (~7);  //这里size不能是负数，向上对齐到8字节
			bool hasfree = (size + PTR_HEAD_SIZE) <= mHasMemSize;
			return hasfree;
		}


		//当前池已经分配出去的对象数量(包含已经释放的)
		std::uint32_t getAlloctedNum() { return mAllocPtrNum; }


	protected:
		char* mSystemMemPtr;  //内存地址
		char* mCurMemPtr; //下一个可分配的指针地址
		size_t mTotalMemLen;
		int mAllocPtrNum;  //分配了多少个出去，当为0的时候表示池可以被释放了
		unsigned int mHasMemSize;  //还剩余的可分配内存大小


	};


	class NetPackageMemPoolManager
	{
	public:

		NetPackageMemPoolManager()
		{
			mPoolThread = std::this_thread::get_id();

			unsigned int totalMemLen = MemPoolSize;
			char* systemMemPtr = (char*)std::malloc(totalMemLen);
			while (!systemMemPtr) {
				systemMemPtr = (char*)std::malloc(totalMemLen);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				printf("Warn: memory not enough, try malloc memory again!");
			}

			MemDataObjPool* newPool = new (systemMemPtr) MemDataObjPool(systemMemPtr);
			mMemObjectPools.push_back(newPool);

		}
		virtual ~NetPackageMemPoolManager()
		{
			assert(mPoolThread == std::this_thread::get_id() && "error: must destroy at same thread!");

			mPoolsMutex.lock();
			for (size_t i = 0; i < mRUsePools.size(); i++)
			{
				MemDataObjPool* systemMemPtr = mRUsePools.at(i);
				free(systemMemPtr);
			}
			mRUsePools.clear();

			for (size_t i = 0; i < mSubMitOtherThreadMemPools.size(); i++)
			{
				MemDataObjPool* systemMemPtr = mSubMitOtherThreadMemPools.at(i);
				free(systemMemPtr);
			}
			mSubMitOtherThreadMemPools.clear();
			mPoolsMutex.unlock();

		}

		//目前会按照8字节对齐分配，size不可以超过 MemPoolSize - sizeof(MemDataObjPool)，最大接近MemPoolSize(1M)
		char* allocPtr(int size)
		{
			assert(mPoolThread == std::this_thread::get_id() && "error: allocPtr must call at pool thread!");
			assert(size < MemPoolSize - sizeof(MemDataObjPool) && "error: only support allocMemDataObj size samll than MemPoolSize byte!");
			
			if (!mMemObjectPools.back()->hasFreeMem(size))
			{
				bool reuse = false;
				mPoolsMutex.lock();
				if (mRUsePools.size() > 0)
				{
					MemDataObjPool* newPool = mRUsePools.back();
					mRUsePools.pop_back();
					mMemObjectPools.push_back(newPool);
					reuse = true;
				}
				mPoolsMutex.unlock();

				if (!reuse)
				{
					unsigned int totalMemLen = MemPoolSize;
					char* systemMemPtr = (char*)std::malloc(totalMemLen);
					while (!systemMemPtr) {
						systemMemPtr = (char*)std::malloc(totalMemLen);
						std::this_thread::sleep_for(std::chrono::milliseconds(1));
						printf("Warn: memory not enough, try malloc memory again!");
					}

					MemDataObjPool* newPool = new (systemMemPtr) MemDataObjPool(systemMemPtr);
					mMemObjectPools.push_back(newPool);
				}
			}
		
			return mMemObjectPools.back()->allocPtr(size);
		}


		void freePtr(char* ptr)
		{
			assert(mPoolThread == std::this_thread::get_id() && "error: freePtr must call at pool thread!");
			if (!ptr)
				return;

			char* realPtr = ptr - PTR_HEAD_SIZE;

			unsigned long long ptrHead;
			std::memcpy(&ptrHead, realPtr, sizeof(ptrHead));

			unsigned long long offset = (ptrHead >> 32);  // &0xFFFFFFFFULL;
			//unsigned int size = static_cast<unsigned int>(ptrHead & 0xFFFFFFFFULL);

			char* memPoolPtr = realPtr - offset;

			reinterpret_cast<MemDataObjPool*>(memPoolPtr)->freePtr(ptr);

		}

		//在当前线程调用提交到另外一个线程去处理
		void subMitAllMemPools()
		{
			assert(mPoolThread == std::this_thread::get_id() && "error: subMitAllMemPools must call at pool thread!");

			mPoolsMutex.lock();
			for (size_t i = 0; i < mMemObjectPools.size(); i++)
			{
				mSubMitOtherThreadMemPools.push_back(mMemObjectPools[i]);
			}
			mMemObjectPools.clear();
			mPoolsMutex.unlock();

			//立即放一个内存池回去不然下次分配失败报错
			unsigned int totalMemLen = MemPoolSize;
			char* systemMemPtr = (char*)std::malloc(totalMemLen);
			while (!systemMemPtr) {
				systemMemPtr = (char*)std::malloc(totalMemLen);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				printf("Warn: memory not enough, try malloc memory again!");
			}

			MemDataObjPool* newPool = new (systemMemPtr) MemDataObjPool(systemMemPtr);
			mMemObjectPools.push_back(newPool);
		}

		void getAllSubMitMemPools(std::vector<MemDataObjPool*>& outPools)
		{
			mPoolThread = std::this_thread::get_id();

			mPoolsMutex.lock();
			outPools.reserve(mSubMitOtherThreadMemPools.size());
			outPools.swap(mSubMitOtherThreadMemPools);
			mPoolsMutex.unlock();
		}

		//回收所有已经没有被占用的空闲内存池
		//分配指针只前进不回退，不回收的话内存会随收包数量无限增长
		void recycleIdlePools()
		{
			assert(mPoolThread == std::this_thread::get_id() && "error: recycleIdlePools must call at pool thread!");

			mPoolsMutex.lock();
			for (size_t i = 0; i + 1 < mMemObjectPools.size(); )
			{
				if (mMemObjectPools[i]->getAlloctedNum() == 0)
				{
					MemDataObjPool* pool = mMemObjectPools[i];
					mMemObjectPools[i] = mMemObjectPools.back();
					mMemObjectPools.pop_back();
					pool->reUsePool();
					mRUsePools.push_back(pool);
				}
				else
				{
					i++;
				}
			}
			mPoolsMutex.unlock();
		}

		//从另外一个线程调用，归还内存池
		void reUseMemPool(MemDataObjPool* pool)
		{
			assert(mPoolThread == std::this_thread::get_id() && "error: reUseMemPool must call at pool thread!");

			mPoolsMutex.lock();
			mRUsePools.push_back(pool);
			pool->reUsePool();
			mPoolsMutex.unlock();
		}

		void getStats(std::string& desStr)
		{
			
		}

	protected:
		std::vector<MemDataObjPool*> mMemObjectPools;
			
		//提交到另外一个线程进行读取的内存池
		std::vector<MemDataObjPool*> mSubMitOtherThreadMemPools;
		//从另外一个线程释放之后归还到当前线程可以复用的内存池
		std::vector<MemDataObjPool*> mRUsePools;
		std::mutex mPoolsMutex;  //锁定 mSubMitOtherThreadMemPools 和 mRUsePools

		//拥有内存池的线程
		std::thread::id mPoolThread;
		

	};



}

#endif

