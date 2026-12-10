/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:20:54 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:20:54 
 */

#ifndef __NetAppManager_h_
#define __NetAppManager_h_


#include <uv.h>  //网络库
#include <string>
#include <thread>
#include <mutex>
#include <vector>

#include "readerwriterqueue/readerwriterqueue.h"


namespace JXNet
{
	
	// 异步写请求，持有待发送数据直到写完成
	struct WriteRequest{
		uv_write_t req;
		std::string data;
	};

	//当前通过p2p链接的用户
	struct P2PUser {
		int userId = 0;
		std::string userName;
		unsigned int sendPackId = 0;
		int ip = 0;
		unsigned short port = 0;
	};

	//p2p客户端，也有可能是服务端，对等连接
	struct P2PNetClient {
		uv_udp_t udp_p2pSocket;
		std::vector<P2PUser> mUserVec;
	};



	enum class MainCommandID : unsigned short
	{
		CMD_NONE = 0,
		CMD_TCP_SEND = 1,  //通过tcp socket向服务器发送数据
		CMD_UDP_SEND,	//通过udp socket 向服务器发送数据
		CMD_P2P_SEND,	//通过p2p的udp socket向其它客户端发送数据
		CMD_STOP,		//停止网络线程
	};


	//从主线程发送到网络线程的操作命令
	class MainThreadCommand
	{
	public:
		MainThreadCommand();
		~MainThreadCommand();

		char* data = nullptr; //必须使用new[] 分配内存，因使用delete[]来释放
		unsigned int dataLen = 0; 
		MainCommandID cmdId;
		bool bFreeData = true;
	};




	enum class MessageId : unsigned short
	{
		MSG_NONE = 0,
		MSG_C2S_UdpConnect = 1,  //客户端udp向服务器发送连接请求
		MSG_S2C_UdpConnect,		//服务端回应客户端连接请求，下发临时Session, 客户端需要带上Session再次发起连接，服务端进行校验防止伪冒和被劫持伪造连接
		
		MSG_Register,  //注册
		MSG_Login, //登录
		MSG_GetUsers, //获取当前在线的用户
	
	
	};

	

	class NetPackage
	{
	public:
		NetPackage(char* poolPtr, unsigned int len);
		NetPackage(MessageId id, char* poolPtr, unsigned int len);
		~NetPackage();
		MessageId msgId;
		unsigned short dataLen = 0;
		unsigned int pkgId = 0;  //包的唯一递增Id，防止重放攻击
		unsigned int sendTick = 0; //包发送的时候服务器端的tick， 超时丢弃处理
		//只读数据块地址，不能手动释放
		const char* pDataStart = nullptr;
	
	private:
		//原始共享内存池队列里面的地址，用完后归还，不能释放，网络线程结束时统一释放
		char* pPoolPtr;
		unsigned int totalLen;

		friend class ShareDataMem;
	};

	class ShareDataMem
	{
	public:
		ShareDataMem();
		ShareDataMem(NetPackage& pkg);
		~ShareDataMem();

		char* memPtr = nullptr;
		unsigned int dataLen = 0;
	};



	class NetAppManager
	{

	public:
		//必须是虚函数，否则子类不能正确析构
		virtual ~NetAppManager();
		static NetAppManager* getInstance();

	
		void net_thread_loop(NetAppManager* netMgr);

		void update(float dtime);

		bool start(int tcpPort, int udpPort);

		void stop();

		void send_text(const std::string& text);

		void send_tcp_data(const char* data, unsigned int dataLen, bool freeData = true);

		void send_udp_data(const char* data, unsigned int dataLen, bool freeData = true);

		//在将数据包分配到主线程处理
		void handle_net_package(NetPackage& package);



		//下面这些函数不可以在非网络线程调用
		void _on_connect(uv_connect_t* /*req*/, int status);

		void _on_stdin_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf);

		void _on_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf);
		//udp接受到数据回调addr表示对端地址
		void _on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags);


		void _on_timer(uv_timer_t* /*handle*/);

		void _on_async_cmd(uv_async_t* h);

		void _close_all();


	protected:
		void do_udp_connect();


	private:
		NetAppManager();
		//唯一实例
		static NetAppManager* mInstance;

		std::thread* mNetThread = nullptr;
		//主线程投递到网络线程的命令队列
		std::vector<MainThreadCommand*> mCommandVec;
		std::mutex mCommadMutex;

		//无锁队列，网络线程产生的数据包，在主线程解析处理
		moodycamel::ReaderWriterQueue<NetPackage> mNetPackageQueue;


		//不可在主线程访问，只能在Net线程访问
		//{
			uv_loop_t* m_loop = nullptr;
			uv_tcp_t m_tcp_socket;   //公网服务器客户端，处理下载等任务
			uv_udp_t m_udp_socket;   //公网服务器客户端，当p2p连接失败发送udp包给服务器做中转用
			sockaddr_in m_server_addr{};
			uv_async_t m_async;
			uv_tty_t m_stdin_tty;
			uv_timer_t m_timer;
			bool b_connected = false;
			bool stdin_is_tty = false;


			//p2p客户端，也有可能是服务端，对等连接
			uv_udp_t m_udp_p2pSocket;
			int m_p2p_port;		//tcp和udp共用同一个端口
			std::vector<P2PUser> mUserVec;
		//}

	
	};




}




#endif // #ifndef __NetAppManager_h_
