/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:20:49
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:20:49
 */

//#include <cerrno>


#include "DataManager.h"
#include "TaskManager.h"

#include <functional>


namespace JXNet
{
    DataManager* DataManager::mInstance = nullptr;

    

    DataManager::DataManager()
	{

	}

    std::string DataManager::current_timestamp()
    {
        std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_s(&local, &now);

        char text[32] = { 0 };
        std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
        return std::string(text);
    }

    DataManager::~DataManager()
	{
	
	}



    DataManager* DataManager::getInstance()
	{
		if (mInstance == NULL)
		{
			mInstance = new DataManager();
		}
		return mInstance;
	}

    

	bool DataManager::start(std::string& databasePath)
	{
        init_database(databasePath);
		
		return true;
	}

    void DataManager::stop()
    {
        
    }

    std::pair<bool, int> DataManager::handle_register(const std::string& userName, const std::string& passWord)
    {
       
        std::string username = userName;
        std::string password = passWord;

         while (!password.empty() && password.back() == ' ') {
            password.pop_back();
        }

        
        const char* sql = "INSERT INTO users(username, password, created_at) VALUES(?, ?, ?);";
        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            std::fprintf(stderr, "[DB] prepare failed: %s\n", sqlite3_errmsg(m_db));
            return std::make_pair(false, rc);
        }

        std::string created_at = current_timestamp();
        sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, password.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, created_at.c_str(), -1, SQLITE_TRANSIENT);

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc == SQLITE_DONE) {
            std::printf("[DB] registered '%s' at %s\n", username.c_str(), created_at.c_str());
            return std::make_pair(true, rc);
        }
        else if (rc == SQLITE_CONSTRAINT) {
            //send_tcp_text(stream, "REGISTER FAIL username already exists\n");
            return std::make_pair(false, rc);
        }
        else {
            std::fprintf(stderr, "[DB] insert failed: %s\n", sqlite3_errmsg(m_db));
            //send_tcp_text(stream, "REGISTER FAIL database error\n");
            return std::make_pair(false, rc);
        }
    }

	bool DataManager::init_database(std::string& databasePath)
	{
        std::string& db_path = databasePath;
        int rc = sqlite3_open(db_path.c_str(), &m_db);
        if (rc != SQLITE_OK) {
            std::fprintf(stderr, "[DB] open '%s' failed: %s\n", db_path.c_str(), sqlite3_errmsg(m_db));
            sqlite3_close(m_db);
            m_db = nullptr;
            return false;
        }

        const char* sql =
            "CREATE TABLE IF NOT EXISTS users ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "username TEXT NOT NULL UNIQUE,"
            "password TEXT NOT NULL,"
            "created_at TEXT NOT NULL);";

        char* error = nullptr;
        rc = sqlite3_exec(m_db, sql, nullptr, nullptr, &error);
        if (rc != SQLITE_OK) {
            std::fprintf(stderr, "[DB] create table failed: %s\n",
                error != nullptr ? error : sqlite3_errmsg(m_db));
            sqlite3_free(error);
            return false;
        }

        std::printf("[DB] using %s\n", db_path.c_str());
        return true;
	}





} //namespace JXNet

