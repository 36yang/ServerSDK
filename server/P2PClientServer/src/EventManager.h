/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:20:37 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:20:37 
 */
#ifndef __EVENT_MANAGER_h_
#define __EVENT_MANAGER_h_

#include <vector>
#include <unordered_map>
#include <assert.h>


#if defined(DEBUG) || defined(_DEBUG)
 //一些使用上的安全性检查，去掉后性能更高
#define DEBUGEVENTMANAGER 1
#endif // DEBUG


namespace JXEngine
{


class Event
{
public:
	Event(int _eventType, void* _userData = nullptr)
	{
		eventType = _eventType;
		userData = _userData;
	}
	~Event() { };

	void* userData;
	int eventType;
};



class EventListenerInterface
{
public:
	EventListenerInterface() {};
	virtual ~EventListenerInterface() {};

	virtual bool trigger(int eventType, void* userData) { return true; };

	//是否被标记删除，防止在遍历过程中删除导致迭代器失效
	bool bMaskDelete{ false };
};


template<class T>
class EventListener : public EventListenerInterface
{

	typedef bool (T::*pClassFun)(int eventType, void* userData); /*指向类的非静态成员函数的指针*/

public:
	EventListener()
	{
	}
	
	virtual ~EventListener(){ }
	bool trigger(int eventType, void* userData) override
	{ 	
		return (pObject->*fun)(eventType, userData);
	} 

	void bindEventFunction(T* pObj, pClassFun pObjFun)
	{
		this->pObject = pObj;
		this->fun = pObjFun;
	}

public:
	T* pObject; //对象地址
	pClassFun fun;

};




class EventManager
{
public:
	enum EmitMode {
		EmitQueue = 0, //排队模式，事件到帧监听回调时才被处理
		EmitImmediately = 1 //立即模式，事件立马发送给监听者处理
	};


	//实例一 在帧开始更新
	static EventManager* mInstance;

	virtual ~EventManager()
	{ 
		currentTriggerMsgList.clear();
		toTriggerMsgList.clear();


		for (std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator it = mEventListenerList.begin(); it!=mEventListenerList.end(); ++it)
		{
			delete it->second;
		}
		mEventListenerList.clear();
	}

	static EventManager* getInstance()
	{
		if (mInstance == NULL)
		{
			mInstance = new EventManager();
		}
		return mInstance;
	}


	void update()
	{
		if (toTriggerMsgList.size() == 0)
			return;

		currentTriggerMsgList.swap(toTriggerMsgList);

		std::unordered_map<int, std::vector<EventListenerInterface*>*> currentEventListenerList;
		currentEventListenerList.swap(mEventListenerList);


		assert(toTriggerMsgList.size() == 0 && "不科学toTriggerMsgList应该为0" );
		
		for (int i = 0; i < currentTriggerMsgList.size(); i++)
		{	
			Event& msg = currentTriggerMsgList.at(i);
			std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator it = currentEventListenerList.find(msg.eventType);
			if (it != currentEventListenerList.end())
			{
			     std::vector<EventListenerInterface*>* listenerList = it->second;
				 for (std::vector<EventListenerInterface*>::iterator itr = listenerList->begin(); itr != listenerList->end(); itr++)
				 {
					 if (!(*itr)->bMaskDelete)
					 {
						 if (!(*itr)->trigger(msg.eventType, msg.userData))  //如果返回false，停止消息分发
						 {
							 break;
						 }
					 }
				 }
			}
		}//for


		//将标记为删除的真正删除
		for (size_t i = 0; i < hasRemoveListenerEventList.size(); i++)
		{
			int removeEventType = hasRemoveListenerEventList[i];

			std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator it = currentEventListenerList.find(removeEventType);
			if (it != currentEventListenerList.end())
			{
				std::vector<EventListenerInterface*>* listenerList = it->second;
				for (int i=0; i<listenerList->size();)
				{
					if (listenerList->at(i)->bMaskDelete)
					{
						listenerList->at(i) = listenerList->back();
						listenerList->pop_back();
					}
					else
					{
						i++;
					}
				}
				if (listenerList->size() == 0)
				{
					currentEventListenerList.erase(it);
					delete listenerList;
				}
			}
		}

		//将在事件回调过程中添加的事件合并到当前事件列表
		for (std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator itr = mEventListenerList.begin(); itr != mEventListenerList.end(); itr++)
		{
			std::vector<EventListenerInterface*>* newlistenerList = itr->second;
			std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator jtr = currentEventListenerList.find(itr->first);
			if (jtr != currentEventListenerList.end())
			{
				std::vector<EventListenerInterface*>* oldlistenerList = jtr->second;
				oldlistenerList->reserve(oldlistenerList->size() + newlistenerList->size());
				for (size_t i = 0; i < newlistenerList->size(); i++)
				{
					oldlistenerList->push_back(newlistenerList->at(i));
				}
			}
			else
			{
				std::vector<EventListenerInterface*>* oldlistenerList = new std::vector<EventListenerInterface*>();
				oldlistenerList->swap(*newlistenerList);
				currentEventListenerList.insert(std::make_pair(itr->first, oldlistenerList));
			}

			//将合并完成之后的容器内存释放
			delete newlistenerList;
		}

		mEventListenerList.clear();
		//交换容器
		mEventListenerList.swap(currentEventListenerList);


		//释放所有已经被处理过的消息
		currentTriggerMsgList.clear();
	}  



	/************************************************************************/
	/* 添加一个事件监听函数， 当使用emitEvent(int eventType)函数发送一个相同的消息后可使该函数触发
	/************************************************************************/
	template<class T>
	void addEventListener(T* pObject, bool (T::*pClassFun)(int, void*), int eventType)
	{
		EventListener<T>* newListener = new EventListener<T>();
		newListener->bindEventFunction(pObject, pClassFun);

		std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator it = mEventListenerList.find(eventType);
		if (it == mEventListenerList.end())
		{
			std::vector<EventListenerInterface*>* newEventListeners = new std::vector<EventListenerInterface*>();
			newEventListeners->push_back(newListener);
			mEventListenerList.insert(std::make_pair(eventType, newEventListeners));
		}
		else
		{
#ifdef  DEBUGEVENTMANAGER
			std::vector<EventListenerInterface*>* listenerList = it->second;
			for (std::vector<EventListenerInterface*>::iterator it2 = listenerList->begin(); it2 != listenerList->end(); it2++)
			{
				EventListener<T>* listener = (EventListener<T>*)*it2;
				if (listener->pObject == pObject)
				{
					if (listener->fun == pClassFun)
					{
						assert(true && "you has add the listener twice!");  //重复添加同一个监听
						return;
					}
				}
			}
#endif //DEBUGEVENTMANAGER

			it->second->push_back(newListener);
		}
	}

	
	//发送一个事件，事件类型， 事件自定义数据，事件发送类型(立即发送或者加入队列)
	void emitEvent(int eventType, void* eventData = nullptr, EmitMode emitMode = EmitQueue)
	{
		if (emitMode == EmitQueue) {
			toTriggerMsgList.emplace_back(eventType, eventData); //加入事件队列
		}
		else 
		{  //立即处理

			Event msg(eventType, eventData);
			
			std::unordered_map<int, std::vector<EventListenerInterface*>*> currentEventListenerList;
			currentEventListenerList.swap(mEventListenerList);
			
			std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator it = currentEventListenerList.find(msg.eventType);
			if (it != currentEventListenerList.end())
			{
				std::vector<EventListenerInterface*>* listenerList = it->second;
				for (size_t k = 0; k < listenerList->size(); k++)
				{
					EventListenerInterface* listener = listenerList->at(k);
					for (std::vector<EventListenerInterface*>::iterator itr = listenerList->begin(); itr != listenerList->end(); itr++)
					{
						if (!(*itr)->bMaskDelete)
						{
							if (!(*itr)->trigger(msg.eventType, msg.userData))  //如果返回false，停止消息分发
							{
								break;
							}
						}
					}
				}
			}

			//将在事件回调过程中添加的事件合并到当前事件列表
			for (std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator itr = mEventListenerList.begin(); itr != mEventListenerList.end(); itr++)
			{
				std::vector<EventListenerInterface*>* newlistenerList = itr->second;
				std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator jtr = currentEventListenerList.find(itr->first);
				if (jtr != currentEventListenerList.end())
				{
					std::vector<EventListenerInterface*>* oldlistenerList = jtr->second;
					oldlistenerList->reserve(oldlistenerList->size() + newlistenerList->size());
					for (size_t i = 0; i < newlistenerList->size(); i++)
					{
						oldlistenerList->push_back(newlistenerList->at(i));
					}
				}
				else
				{
					std::vector<EventListenerInterface*>* oldlistenerList = new std::vector<EventListenerInterface*>();
					oldlistenerList->swap(*newlistenerList);
					currentEventListenerList.insert(std::make_pair(itr->first, oldlistenerList));
				}

				//将合并完成之后的容器内存释放
				delete newlistenerList;
			}

			mEventListenerList.clear();
			//交换容器
			mEventListenerList.swap(currentEventListenerList);
	
		}
		


	}

	template<class T>
	void removeEventListener(T* pObject,  bool (T::*pClassFun)(int, void*), int eventType)
	{
		std::unordered_map<int, std::vector<EventListenerInterface*>*>::iterator itres = mEventListenerList.find(eventType);
		if (itres != mEventListenerList.end())
		{
			std::vector<EventListenerInterface*>* listenerList = itres->second;
			
			for (size_t i = 0; i < listenerList->size(); i++)
			{
				EventListenerInterface* listeninterface = listenerList->at(i);
				EventListener<T>* listener = (EventListener<T>*)listeninterface;
				if (listener->pObject == pObject)
				{
					if (listener->fun == pClassFun)
					{
						listener->bMaskDelete = true;  //只是标记删除不真正删除
						hasRemoveListenerEventList.push_back(eventType);
						break;
					}
				}
			
			}
		}
	}



private:
	//隐藏构造函数使用单例模式
	EventManager()
	{ 
		toTriggerMsgList.reserve(8);
		currentTriggerMsgList.reserve(8);

#ifdef  DEBUGEVENTMANAGER
		 bCheckRecursion = false;
#endif //  DEBUGEVENTMANAGER

	}

	std::unordered_map<int, std::vector<EventListenerInterface*>*> mEventListenerList;

	//待处理的消息事件
	std::vector<Event> toTriggerMsgList;
	std::vector<Event> currentTriggerMsgList;
	//删除的时候只是标记没有真正删除，通过这个容器避免删除的时候再去遍历找所有
	std::vector<int> hasRemoveListenerEventList;


#ifdef  DEBUGEVENTMANAGER
	//检查是否递归调用，在消息响应函数中调用添加或者移除消息监听是不安全的
	bool bCheckRecursion;

#endif //  DEBUGEVENTMANAGER


};


}


#endif // #ifndef __JXTaskManager_h_
