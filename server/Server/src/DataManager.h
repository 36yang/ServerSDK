/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:20:54 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:20:54 
 */

#ifndef __DataManager_h_
#define __DataManager_h_

#include <string>
#include <thread>
#include <mutex>
#include <vector>

#include <sqlite3.h>


namespace JXNet
{
	
	
	//当前通过p2p链接的用户
	struct P2PUser {
		int userId = 0;
		std::string userName;
		unsigned int sendPackId = 0;
		int ip = 0;
		unsigned short port = 0;
	};


	




	class DataManager
	{

	public:
		//必须是虚函数，否则子类不能正确析构
		virtual ~DataManager();
		static DataManager* getInstance();

	
		bool start(std::string& databasePath);

		void stop();

		//第一个返回值是是否成功，第二个是数据库的错误码
		std::pair<bool, int> handle_register(const std::string& userName, const std::string& passWord);
	protected:
		bool init_database(std::string& databasePath);



	private:
		DataManager();
		
		
		std::string current_timestamp();

		//唯一实例
		static DataManager* mInstance;
		sqlite3* m_db = nullptr;
	
	};




}




#endif // #ifndef __NetAppManager_h_
