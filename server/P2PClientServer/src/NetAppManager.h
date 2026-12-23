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

#include <kcp/ikcp.h>
#include "readerwriterqueue/readerwriterqueue.h"
#include "parallel_hashmap/phmap.h"

namespace JXNet
{

#define MAX_PACKET_SIZE 1400
#define KCP_UDP_MTU  1320
#define KCP_OUT_HEADER_SIZE 1  //额外1字节头区分可靠或者不可靠信道（不可靠信道不走kcp
#define RELIABLE_CHANNEL 0b00000011  //可靠信道头
#define UN_RELIABLE_CHANNEL  0b00001111  //不可靠信道头
	
	class NetAppManager;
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


	//同时兼容ipv和ipv6地址，实际服务端绑定ipv4地址只会收到ipv4的客户端连接，但是为了以后有可能兼容绑定ipv6， 使用系统sockaddr_storage类型浪费太多内存
	typedef struct {
		int family; // AF_INET 或者 AF_INET6
		union {
			struct sockaddr_in v4;
			struct sockaddr_in6 v6;
		} addr;
	} PeerAddr;


	struct UdpClient {
		UdpClient() {
			timeoutTime = 0;
			clientData = nullptr;
			clinetState = 0;
		}

		//udp可靠发包用
		ikcpcb* kcp = nullptr;
		std::int64_t timeoutTime; //超时时间,需要减去serverStartTime, 收到客户端心跳包更新，大概三个心跳包时间 + 3s
		void* clientData;
		//struct sockaddr clientAddr;  //sockaddr 仅能支持ipv4
		//支持保存ipv4/ipv6
		PeerAddr clientAddr;  //sockaddr 仅能支持ipv4
		int clinetState;
	};

	struct PeerAddrHash
	{
		size_t operator()(const JXNet::PeerAddr& k) const
		{
			if (k.family == AF_INET) //ipv4 | AF_INET6/ipv6
			{
				return phmap::HashState().combine(k.addr.v4.sin_addr.S_un.S_addr, k.addr.v4.sin_port);
			}
			else // if (k.family == AF_INET6)
			{
				auto st = phmap::HashState();
				const int32_t* paddr = reinterpret_cast<const std::int32_t*>(&k.addr.v6.sin6_addr.u.Word);
				size_t hashKey = st.combine(k.addr.v6.sin6_scope_id, k.addr.v6.sin6_port, paddr[0],
					paddr[1], paddr[2], paddr[3]);
				return hashKey;
			}
		}
	};


	// 单独相等判断
	struct PeerAddrEqual
	{
		bool operator()(const JXNet::PeerAddr& a, const JXNet::PeerAddr& b) const
		{
			if (a.family != b.family)
				return false;

			if (a.family == AF_INET)
			{
				return a.addr.v4.sin_addr.s_addr == b.addr.v4.sin_addr.s_addr
					&& a.addr.v4.sin_port == b.addr.v4.sin_port;
			}
			else if (a.family == AF_INET6)
			{
				// 需要 flowinfo 就加上：a.addr.v6.sin6_flowinfo == b.addr.v6.sin6_flowinfo
				return a.addr.v6.sin6_scope_id == b.addr.v6.sin6_scope_id
					&& a.addr.v6.sin6_port == b.addr.v6.sin6_port
					&& memcmp(&a.addr.v6.sin6_addr, &b.addr.v6.sin6_addr, sizeof(in6_addr)) == 0;
			}
			return false;
		}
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
	class MainSendCommand
	{
	public:
		MainSendCommand();
		~MainSendCommand();

		char* data = nullptr; //必须使用new[] 分配内存，因使用delete[]来释放
		unsigned int dataLen = 0; //实际写入的数据长度
		unsigned int totalLen = 0;   //分配的可写入内存的总长度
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

		friend class NetAppManager;
	};

	struct ShareMemoryData
	{
		char* memPtr;
		unsigned int dataLen;
	};



	class NetAppManager
	{

	public:
		//必须是虚函数，否则子类不能正确析构
		virtual ~NetAppManager();
		static NetAppManager* getInstance();

	
		void net_thread_loop(NetAppManager* netMgr);

		void update(float dtime, void* data);
		//udp连接发送不可靠包，如果指定时间没有收到回复就重新发包，超过次数则报告网络无法连通
		void update_udp_connect(float dtime, void* data);

		bool start(int tcpPort, int udpPort);

		void do_udp_connect();

		//处理服务器返回的连接回复
		bool on_connect_msg(int eventType, void* package);
		
		void stop();

		void send_text(const std::string& text);


		MainSendCommand* createMainSendCommand(MainCommandID id);

		void sendMainCommand(MainSendCommand* sendCmd);

		void send_tcp_data(const char* data, unsigned int dataLen, bool freeData = true);

		void send_udp_data(const char* data, unsigned int dataLen, bool freeData = true);

		//在将数据包分配到主线程处理
		void handle_net_package();



		//下面这些函数不可以在非网络线程调用
		
		void _alloc_udp_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf);
		
		void _on_connect(uv_connect_t* req, int status);

		void _on_tcp_send_done(uv_write_t* req, int status);

		void _on_udp_send_done(uv_udp_send_t* req, int status);

		void _on_stdin_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf);

		void _on_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf);
		//udp接受到数据回调addr表示对端地址
		void _on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags);


		void _on_timer(uv_timer_t* /*handle*/);

		void _on_async_cmd(uv_async_t* h);

		void _close_all();


	protected:
		

	private:
		NetAppManager();
		//唯一实例
		static NetAppManager* mInstance;

		std::thread* mNetThread = nullptr;
	

		//主线程发送数据的内存池，发送数据写入的内存从这申请，内存池队列，必须从网络线程初始化和入队
		moodycamel::ReaderWriterQueue<ShareMemoryData> mSendDataMemoryQueue;
		//主线程发送数据的内存池的基地址，默认初始化1M
		char* mSendDataMemory = nullptr;
		//网络线程发送的数据的队列，主线程入队，网络线程出队
		moodycamel::ReaderWriterQueue<MainSendCommand*> mSendCmdQueue;



		//网络线程接收数据的内存池，接收数据写入的内存从这申请，内存池队列，必须从主线程初始化和入队,默认初始化6M,每一个都是单独分配可以独立释放
		moodycamel::ReaderWriterQueue<ShareMemoryData> mRecvDataMemoryQueue;
		//无锁队列，网络线程产生的数据包，在主线程解析处理
		moodycamel::ReaderWriterQueue<NetPackage> mNetPackageQueue;





		//不可在主线程访问，只能在Net线程访问
		//{
			uv_loop_t* m_loop = nullptr;
			uv_tcp_t m_tcp_socket;   //公网服务器客户端，处理下载等任务
			uv_udp_t m_udp_socket;   //公网服务器客户端，当p2p连接失败发送udp包给服务器做中转用
			ikcpcb* m_kcp = nullptr;  //可靠udp通信
			sockaddr_in m_server_addr{};
			uv_async_t m_async;
			uv_tty_t m_stdin_tty;
			uv_timer_t m_timer;
			bool b_connected = false;
			bool stdin_is_tty = false;
			unsigned char mUdpConnectTimes = 0; //每3ms一次最多尝试三次连接


			//等待连接的udp客户端
			std::vector<UdpClient> mToConnectUdpClient;
			//已经连接的udp客户端
			phmap::flat_hash_map<PeerAddr, UdpClient, PeerAddrHash, PeerAddrEqual> mConnectedUdpClient;

		//}

	
	};




}




#endif // #ifndef __NetAppManager_h_
