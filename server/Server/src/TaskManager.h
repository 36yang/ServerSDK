/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:21:31
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:21:31
 */
#ifndef __JXTaskManager_h_
#define __JXTaskManager_h_


#include <vector>
#include <unordered_map>
#include <mutex>
#include <assert.h>

namespace JXEngine
{

	class TaskInterFace
	{

	public:
		TaskInterFace() {};
		virtual ~TaskInterFace() {};
		virtual void update(float dt, void* data) {};

		void* pObjectAddress;    //对象地址

		//需要执行的次数
		int mRunTimes;
		//执行的间隔时间,毫秒,默认0表示每帧都执行
		float mSkipTimes;
		//任务延迟执行的帧数,默认立即执行
		int mDelayFrames;

		//记录经过的总时间,根据任务间隔判断是否需要执行
		float deltaTimes;

		//标记任务删除，当更新任务的时候，可能在客户逻辑中删除了任务，会导致迭代器失效。因此删除操作实际只是表记任务为删除状态
		//并未真正将任务从列表删除，而是更新完成后根据次标志统一删除
		bool _bmaskDeleted;

		//任务数据，不会自动释放内存
		void* taskData;
	};

	template<class T>
	class Task : public TaskInterFace
	{

		typedef void (T::* pClassFun)(float, void*); /*指向类的非静态成员函数的指针*/

	public:
		Task()
		{
			mRunTimes = -1;
			mSkipTimes = 0.0f;
			mDelayFrames = 0;
			deltaTimes = 0.0f;
			_bmaskDeleted = false;
			taskData = nullptr;
		}
		Task(int runTimes, float skipTimes, int delayFrames, void* userData)
		{
			mRunTimes = runTimes;
			mSkipTimes = skipTimes;
			mDelayFrames = delayFrames;
			taskData = userData;
			deltaTimes = 0.0f;
			_bmaskDeleted = false;
		}
		virtual ~Task() {}
		void update(float dt, void* data) override
		{
			(pObject->*fun)(dt, data);
		}

		void addTaskFunction(T* pObj, pClassFun pObjFun)
		{
			this->pObject = pObj;
			this->fun = pObjFun;
			pObjectAddress = pObj;
		}

	public:
		T* pObject;
		pClassFun fun;

	};




	class TaskManager
	{

	public:
		virtual ~TaskManager() {}

		static TaskManager* getInstance()
		{
			if (mInstance == NULL)
			{
				mInstance = new TaskManager();
			}
			return mInstance;
		}

		static TaskManager* getDelayInstance()
		{
			if (mDelayInstace == NULL)
			{
				mDelayInstace = new TaskManager();
			}
			return mDelayInstace;
		}


		void update(float dt)
		{
			//多线程安全
			std::lock_guard<std::recursive_mutex> guard(m_taskMutex);

			std::vector<TaskInterFace*> tempExecTaskList;
			tempExecTaskList.swap(m_taskList);
			m_taskList.reserve(tempExecTaskList.size());


			for (int i = 0; i < tempExecTaskList.size(); ++i)
			{
				TaskInterFace* task = tempExecTaskList.at(i);
				if (task->_bmaskDeleted == false)
				{
					if (task->mDelayFrames > 0)
					{
						task->mDelayFrames -= 1;
						continue;
					}

					task->deltaTimes += dt;
					if (task->deltaTimes >= task->mSkipTimes)
					{
						if (task->mRunTimes != 0)
						{
							task->update(task->deltaTimes, task->taskData);  //这里客户逻辑若执行删除或添加任务操作可能导致当前迭代器失效，因此删除操作实际未对列表执行移除任务，只是表记
							if (task->mRunTimes > 0)
							{
								task->mRunTimes -= 1;
							}
						}
						else
						{
							task->_bmaskDeleted = true;
							continue;
						}
						task->deltaTimes = 0.0f;
					}

				}//!_bmaskDeleted

			}//for

			std::vector<TaskInterFace*> newAddTask;
			//保证后加入的任务后执行，帧更新过程中加入的任务下一帧执行
			newAddTask.swap(m_taskList);
			m_taskList.reserve(newAddTask.size() + tempExecTaskList.size());
			for (int i = 0; i < tempExecTaskList.size(); i++)
			{
				TaskInterFace* tempTask = tempExecTaskList[i];
				if (tempTask->_bmaskDeleted == false) {
					m_taskList.push_back(tempTask);
				}
				else {
					std::unordered_map<void*, std::vector< TaskInterFace*>>::iterator itr = m_taskMap.find(tempTask->pObjectAddress);
					if (itr != m_taskMap.end()) {
						std::vector<TaskInterFace*>& taskFuncList = itr->second;
						for (int i = taskFuncList.size() - 1; i > -1; i--) {
							if (tempTask == taskFuncList[i]) {
								taskFuncList[i] = taskFuncList.back();
								taskFuncList.pop_back();
								break;
							}
						}
						if (taskFuncList.size() == 0)
							m_taskMap.erase(itr);
					}
				}
			}
			for (int i = 0; i < newAddTask.size(); i++)
			{
				if (newAddTask[i]->_bmaskDeleted == false) {
					m_taskList.push_back(newAddTask[i]);
				}
			}

		}



		template<class T>
		void addTaskFunction(T* pObject, void (T::* pClassFun)(float, void*))
		{
			addTaskFunction(pObject, pClassFun, -1);
		}


		template<class T>
		void addOnceTaskFunction(T* pObject, void (T::* pClassFun)(float, void*))
		{
			addTaskFunction(pObject, pClassFun, 1);
		}



		/************************************************************************/
		/* 添加任务调度函数，
		pObject 任务函数所在对象
		pClassFun 要执行的任务函数
		runTimes 任务函数执行的次数，默认-1表示一直执行，直到用户移除任务，为0则任务函数会被自动移除
		skipTimes 任务函数执行间隔的时间，单位秒，默认0 表示每帧都执行
		delayFrames 任务延迟执行的帧数，默认为0表示立即执行*/
		/************************************************************************/
		template<class T>
		void addTaskFunction(T* pObject, void (T::* pClassFun)(float, void*), int runTimes, float skipTimes = 0.0f, int delayFrames = 0, void* _taskData = nullptr)
		{
			//多线程安全
			std::lock_guard<std::recursive_mutex> guard(m_taskMutex);

			assert(!hasTaskFunction(pObject, pClassFun) && "TaskManager::addTaskfunciton: Can not add the TaskFunction  once more!");

			Task<T>* mTask = new Task<T>(runTimes, skipTimes, delayFrames, _taskData);
			mTask->addTaskFunction(pObject, pClassFun);

			m_taskList.push_back(mTask);
			std::unordered_map<void*, std::vector< TaskInterFace*>>::iterator itr = m_taskMap.find(pObject);
			if (itr != m_taskMap.end()) {
				itr->second.push_back(mTask);
			}
			else {
				std::vector<TaskInterFace*> newFuncList;
				newFuncList.push_back(mTask);
				m_taskMap.insert(std::make_pair(pObject, newFuncList));
			}
			m_hasNewTask = true;
		}


		template<class T>
		void removeTaskFunction(T* pObject, void (T::* pClassFun)(float, void*))
		{
			//多线程安全
			std::lock_guard<std::recursive_mutex> guard(m_taskMutex);

			std::unordered_map<void*, std::vector< TaskInterFace*>>::iterator itr = m_taskMap.find(pObject);
			if (itr != m_taskMap.end()) {
				std::vector<TaskInterFace*>& taskFuncList = itr->second;
				for (int i = taskFuncList.size() - 1; i > -1; i--) {
					Task<T>* tempTask = (Task<T>*)taskFuncList[i];
					if (tempTask->fun == pClassFun) {
						tempTask->_bmaskDeleted = true;
						taskFuncList[i] = taskFuncList.back();
						taskFuncList.pop_back();
						break;
					}
				}
				if (taskFuncList.size() == 0)
					m_taskMap.erase(itr);
			}
		}

		/*判断任务函数是否已经存在*/
		template<class T>
		bool hasTaskFunction(T* pObject, void (T::* pClassFun)(float, void*))
		{
			//多线程安全
			std::lock_guard<std::recursive_mutex> guard(m_taskMutex);

			std::unordered_map<void*, std::vector< TaskInterFace*>>::iterator itr = m_taskMap.find(pObject);
			if (itr != m_taskMap.end()) {
				const std::vector<TaskInterFace*>& taskFuncList = itr->second;
				for (int i = taskFuncList.size() - 1; i > -1; i--) {
					Task<T>* tempTask = (Task<T>*)taskFuncList[i];
					if (tempTask->fun == pClassFun)
						return true;
				}
			}

			return false;
		}

		//判断是否有任务需要调度,只考虑当前新加的任务,如果有则渲染帧率不能为0
		bool hasNewTask()
		{
			if (m_hasNewTask) {
				m_hasNewTask = false;
				return true;
			}
			if (m_scheduleFrame > 0) {
				m_scheduleFrame -= 1;
				return true;
			}
			return false;
		}

		//需要强制渲染
		void scheduleRedraw()
		{
			m_scheduleFrame = 100; //强制渲染1s
		}

	private:
		//隐藏构造函数使用单例模式
		TaskManager() : m_hasNewTask(false)
		{
		}
		//任务列表，执行时保证先加入的任务先执行
		std::vector<TaskInterFace*> m_taskList;
		//用来快速查找判断任务存在或者删除任务
		std::unordered_map<void*, std::vector< TaskInterFace*>> m_taskMap;

		bool m_hasNewTask;

		//用来强制渲染
		volatile unsigned char m_scheduleFrame = 0;

		//实例一 渲染线程在帧开始更新
		static TaskManager* mInstance;

		//实例二 渲染线程在帧结束更新
		static TaskManager* mDelayInstace;

		//多线程锁
		std::recursive_mutex m_taskMutex;

	};


}


#endif // #ifndef __JXTaskManager_h_
