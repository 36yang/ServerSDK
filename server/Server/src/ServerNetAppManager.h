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
#include <chrono>

#include <kcp/ikcp.h>
#include "readerwriterqueue/readerwriterqueue.h"
#include "parallel_hashmap/phmap.h"
#include "NetPackageMemPoolManager.h"

namespace JXNet
{


#define MAX_PACKET_SIZE 1400
#define KCP_UDP_MTU  1320
#define KCP_OUT_HEADER_SIZE 1  //额外1字节头区分可靠或者不可靠信道（不可靠信道不走kcp
#define RELIABLE_CHANNEL 0b00000011  //可靠信道头
#define UN_RELIABLE_CHANNEL  0b00001111  //不可靠信道头




	// 每个 TCP 客户端的上下文
	struct TcpClient {
		uv_tcp_t handle;
		std::string buffer;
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
	//struct PeerAddrEqual
	//{
	//	bool operator()(const JXNet::PeerAddr& a, const JXNet::PeerAddr& b) const
	//	{
	//		if (a.family != b.family)
	//			return false;

	//		if (a.family == AF_INET)
	//		{
	//			return a.addr.v4.sin_addr.s_addr == b.addr.v4.sin_addr.s_addr
	//				&& a.addr.v4.sin_port == b.addr.v4.sin_port;
	//		}
	//		else if (a.family == AF_INET6)
	//		{
	//			// 需要 flowinfo 就加上：a.addr.v6.sin6_flowinfo == b.addr.v6.sin6_flowinfo
	//			return a.addr.v6.sin6_scope_id == b.addr.v6.sin6_scope_id
	//				&& a.addr.v6.sin6_port == b.addr.v6.sin6_port
	//				&& memcmp(&a.addr.v6.sin6_addr, &b.addr.v6.sin6_addr, sizeof(in6_addr)) == 0;
	//		}
	//		return false;
	//	}
	//};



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
		NetPackage(char* poolPtr, unsigned int buflen, unsigned int readlen);
		NetPackage(MessageId id, char* poolPtr, unsigned int buflen, unsigned int readlen);
		~NetPackage();
		MessageId msgId;
		unsigned short dataLen = 0; //实际数据的长度
		unsigned short pkgId = 0;  //包的唯一递增Id，防止重放攻击
		unsigned int sendTick = 0; //包发送的时候服务器端的tick， 超时丢弃处理
		//只读数据块地址，不能手动释放
		const char* pDataStart = nullptr;
	
	private:
		//原始共享内存池队列里面的地址，用完后归还，不能释放，网络线程结束时统一释放
		char* pPoolPtr;
		unsigned int bufLen; //整个内存分配的buf的长度，复用时判断用

		friend class ShareDataMem;
	};



	// 异步写请求，持有待发送数据直到写完成
	class WriteRequest {
	public:
		WriteRequest(char* buf, int len, bool free);

		uv_write_t req;
		char* pBuf = nullptr;
		int bufLen = 0;
		bool bFree = false;
	};



	class ServerNetAppManager
	{

	public:
		//必须是虚函数，否则子类不能正确析构
		virtual ~ServerNetAppManager();
		static ServerNetAppManager* getInstance();

	
		void net_thread_loop(ServerNetAppManager* netMgr);

		void update(float dtime);

		bool start(int tcpPort, int udpPort);

		void stop();

		void send_text(const std::string& text);

		void send_reliable_udp_msg(PeerAddr& dstAddr, const void* data, int len);

		void send_unreliable(PeerAddr& dstAddr, const void* data, int len);

		//主线程调用，将所有发送队列数据提交到网络线程
		void subMitAllSendPackageToNetThread();



		//在将数据包分配到主线程处理
		bool handle_net_package(NetPackage& package);
		//数据包处理完成之后内存归还到网络线程复用
		void reuse_net_package(NetPackage& package);

		//生成确定序列随机数，初始种子一样结果一样
		//uint32_t s = 12345;
		//uint32_t r1 = pcg32(&s);
		//uint32_t r2 = pcg32(&s);
		//uint32_t r3 = pcg32(&s);
		uint32_t pcg32(uint32_t* state) {
			uint64_t x = *state * 6364136223846793005ULL + 1442695040888963407ULL;
			*state = (uint32_t)x;
			return (uint32_t)(x >> 32);
		}


		//下面这些函数不可以在非网络线程调用
			
		void _on_prepare_cb(uv_prepare_t* handle); //// 每轮进入IO 等待前执行
		
		void _on_check_cb(uv_check_t* handle);	// 每轮 IO 处理后执行

		
		void _on_new_tcp_connection(uv_stream_t* server, int status);

		void _on_tcp_client_closed(uv_handle_t* handle);


		void _on_tcp_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf);
		//udp接受到数据回调addr表示对端地址
		void _on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags);


		void _on_async_cmd(uv_async_t* h);

		void _close_all();


	protected:
		void on_udp_connect();
		//网络线程自己处理内部连接协议相关包
		void handle_udp_net_message(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags);

		//服务器启动时间us
		static std::chrono::steady_clock::time_point serverStartTime;
		static std::int64_t connectTimeOutTime;  //连接超时时间

		//网络线程共享内存池,接收消息分配内存用
		NetPackageMemPoolManager* mNetThreadMemPoolMgr;
		
		//主线程发送数据内存池，发送消息分配内存用
		NetPackageMemPoolManager* mMainThreadMemPoolMgr;

	private:
		ServerNetAppManager();
		//唯一实例
		static ServerNetAppManager* mInstance;

		std::thread* mNetThread = nullptr;
		//主线程投递到网络线程的命令队列
		std::vector<MainThreadCommand*> mCommandVec;
		std::mutex mCommadMutex;


	
		//主线程持有，主线程发送数据临时发送队列
		std::vector<WriteRequest> mToSendPackageQueue;
		//网络线程持有，正在发送的数据包队列，直接和主线程的队列交换内存
		std::vector< WriteRequest> mSendingPackageQueue;
		std::mutex mSendQueueMutex;  //发送队列交换时的锁
		//int mLastToSendQueueLen;  //记录上一帧的对列大小预分配120%的容量，或者小于70%释放多余分配



		//网络线程产生的数据包，在主线程解析处理
		std::vector<NetPackage> mNetReceivePackageQueue;
		
		//记录主线程的线程id，调试用，防止部分函数跨线程调用
		std::thread::id mainThreadId;


		//不可在主线程访问，只能在Net线程访问
		//{
			uv_loop_t* m_loop = nullptr;
			uv_tcp_t m_tcp_socket;   //公网服务器客户端，处理下载等任务
			uv_udp_t m_udp_socket;   //公网服务器客户端，当p2p连接失败发送udp包给服务器做中转用
			sockaddr_in m_server_addr{};
			uv_async_t m_async;  //主线程唤醒网络线程用
			uv_prepare_t m_prepare_t; //uv每次进入IO等待期执行回调
			uv_check_t m_check_t; //uv每次IO完成后执行回调




			//等待连接的udp客户端
			std::vector<UdpClient> mToConnectUdpClient;
			//已经连接的udp客户端
			phmap::flat_hash_map<PeerAddr, UdpClient, PeerAddrHash> mConnectedUdpClient;
			//phmap::parallel_flat_hash_map<int, int> m;//需要并发访问用parallel

		//}

	
		

	};




}




#endif // #ifndef __NetAppManager_h_
