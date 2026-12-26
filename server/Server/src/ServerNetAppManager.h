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
#include <deque>
#include <chrono>
#include <random>
#include <atomic>
#include <condition_variable>
#include <cstdint>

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
#define HANDSHAKE_CHANNEL  0b00000001  //握手信道头，明文且不走kcp

#define SESSION_STRING_LEN 32  //session 十六进制字符串长度
#define PENDING_CONNECT_TIMEOUT_MS 5000  //待连接会话有效期
#define CONNECTED_IDLE_TIMEOUT_MS 15000  //已连接用户无包超时时间
#define MAX_PENDING_CONNECT_CLIENT 4096  //待连接队列上限，防洪水
#define NET_TICK_INTERVAL_MS 20  //网络线程定时器间隔


	//握手包结果码
	enum class UdpConnectResult : std::uint8_t
	{
		OK = 0,
		SESSION_INVALID = 1,  //session 不存在或者已过期
		ADDR_MISMATCH = 2,    //二次连接的来源地址与首次不一致
		SERVER_BUSY = 3,      //待连接队列已满
	};

	//所有握手包统一使用这个固定长度结构，紧跟1字节信道头
#pragma pack(push, 1)
	struct UdpHandshake
	{
		std::uint16_t msgId;   //MessageId
		std::uint32_t seq;     //客户端握手序号，服务端原样回显
		std::uint32_t conv;    //服务端下发，客户端用它创建kcp
		std::uint8_t result;   //UdpConnectResult
		char session[SESSION_STRING_LEN + 1];  //十六进制session字符串
	};
#pragma pack(pop)

#define HANDSHAKE_PACKET_SIZE (KCP_OUT_HEADER_SIZE + sizeof(UdpHandshake))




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


	//UdpClient 处于待连接还是已连接
	enum class UdpClientState : int
	{
		PENDING = 0,
		CONNECTED = 1,
	};

	//客户端句柄：高32位generation防复用，低32位是槽位下标
	using UdpClientHandle = std::uint64_t;

	struct UdpClient {
		UdpClient() {
			kcp = nullptr;
			timeoutTime = 0;
			clinetState = (int)UdpClientState::PENDING;
			conv = 0;
			needFlush = false;
			session[0] = '\0';
		}

		//udp可靠发包用
		ikcpcb* kcp = nullptr;
		std::int64_t timeoutTime; //超时时间(毫秒),相对serverStartTime；待连接阶段是会话过期时间，已连接阶段是空闲过期时间
		//struct sockaddr clientAddr;  //sockaddr 仅能支持ipv4
		//支持保存ipv4/ipv6
		PeerAddr clientAddr;  //sockaddr 仅能支持ipv4
		int clinetState;
		char session[SESSION_STRING_LEN + 1];  //握手阶段下发的会话字符串，固定长度避免每连接堆分配
		std::uint32_t conv = 0;  //kcp 会话号，两端必须一致
		bool needFlush = false;  //本批发送有ikcp_send成功，批处理后需要统一ikcp_flush一次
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
		MSG_C2S_UdpConnectVerify,  //客户端带上session发起二次连接
		MSG_S2C_UdpConnectSuccess, //服务端校验通过，正式接入并返回conv
		MSG_Heartbeat,  //心跳包
	};

	

	class NetPackage
	{
	public:
		//主线程从队列里取包时先构造一个空包
		NetPackage();
		//poolPtr是内存池分配的整块地址，dataStart是去掉信道头之后的数据起始地址
		NetPackage(char* poolPtr, unsigned int buflen, const char* dataStart, unsigned int readlen);
		~NetPackage();
		MessageId msgId;
		unsigned short dataLen = 0; //实际数据的长度
		unsigned short pkgId = 0;  //包的唯一递增Id，防止重放攻击
		unsigned int sendTick = 0; //包发送的时候服务器端的tick， 超时丢弃处理
		//只读数据块地址，不能手动释放
		const char* pDataStart = nullptr;
		//发送这个包的udp客户端地址
		PeerAddr peerAddr{};
		bool bHasPeer = false;
		//已连接数据包对应的客户端句柄，主线程回包时可直接按句柄发送，0表示无
		UdpClientHandle clientHandle = 0;
	
	private:
		//原始共享内存池队列里面的地址，用完后归还，不能释放，网络线程结束时统一释放
		char* pPoolPtr = nullptr;
		unsigned int bufLen = 0; //整个内存分配的buf的长度，复用时判断用

		friend class ShareDataMem;
		friend class ServerNetAppManager;
	};



	// 异步写请求，持有待发送数据直到写完成
	class WriteRequest {
	public:
		enum class Kind : unsigned char
		{
			UDP_UNRELIABLE = 0,
			UDP_RELIABLE = 1,
			TCP_TEXT = 2,
		};

		WriteRequest(char* buf, int len, bool free);

		uv_write_t req;
		uv_udp_send_t udpReq;   //udp异步发送请求，地址在mNetInFlightRequests里保持稳定直到回调
		char* pBuf = nullptr;
		int bufLen = 0;
		bool bFree = false;
		Kind kind = Kind::UDP_UNRELIABLE;
		PeerAddr peerAddr{};
		UdpClientHandle clientHandle = 0;  //优先按句柄定位客户端，0时回退按peerAddr查表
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

		//主线程调用，投递到网络线程走不可靠信道上发送，data会拷贝一份，调用后即可释放
		void send_unreliable(PeerAddr& dstAddr, const void* data, int len);

		//主线程零拷贝发送：直接从主线程发送内存池申请业务体缓冲并返回写指针，写完在帧尾
		//统一调用subMitAllSendPackageToNetThread()提交；返回nullptr表示失败
		//可靠发送直接用alloc_reliable_send_buffer写业务体，不再提供拷贝版封装
		char* alloc_reliable_send_buffer(const PeerAddr& dstAddr, unsigned int len);
		char* alloc_unreliable_send_buffer(const PeerAddr& dstAddr, unsigned int len);
		//按客户端句柄发送（主线程处理NetPackage后用package.clientHandle调用），网络线程直接按槽位定位，无需再查地址表
		char* alloc_reliable_send_buffer(UdpClientHandle clientHandle, unsigned int len);
		char* alloc_unreliable_send_buffer(UdpClientHandle clientHandle, unsigned int len);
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

		//原始udp发送，不添加任何信道头，只允许网络线程调用
		void _send_udp_raw(const PeerAddr& dstAddr, const void* data, int len);


		void _on_prepare_cb(uv_prepare_t* handle); //// 每轮进入IO 等待前执行
		
		void _on_check_cb(uv_check_t* handle);	// 每轮 IO 处理后执行

		
		void _on_new_tcp_connection(uv_stream_t* server, int status);

		void _on_tcp_client_closed(uv_handle_t* handle);


		void _on_tcp_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf);
		//udp接受到数据回调addr表示对端地址
		void _on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags);


		void _on_async_cmd(uv_async_t* h);

		void _close_all();

		//网络线程定时器，驱动kcp收发、超时清理、内存池回收
		void _on_tick_timer(uv_timer_t* handle);


	protected:
		//处理一个完整的udp数据报，data的内存所有权移交给本函数
		void _process_udp_datagram(char* data, ssize_t nread, const struct sockaddr* addr);
		//握手协议状态机
		void _handle_udp_handshake(const char* data, ssize_t nread, const PeerAddr& peer);
		//回握手包
		void _send_handshake_reply(const PeerAddr& peer, std::uint16_t msgId, std::uint32_t seq
			, std::uint32_t conv, UdpConnectResult result, const char* session);
		//把接收到的数据包投递给主线程
		void _push_receive_package(char* poolPtr, unsigned int bufLen, const char* dataStart
			, unsigned int dataLen, const PeerAddr& peer, UdpClientHandle clientHandle);
		//把kcp重组完成的数据全部取出来投递给主线程
		void _drain_kcp_recv(UdpClient& client, const PeerAddr& peer, UdpClientHandle clientHandle);
		//地址查表/槽位/句柄辅助
		static bool _make_ipv4_key(const PeerAddr& peer, std::uint64_t& key);
		std::uint32_t _alloc_client_slot();
		void _free_client_slot(std::uint32_t slotIndex);
		UdpClient* _get_slot_client(std::uint32_t slotIndex);
		UdpClient* _get_client_by_handle(UdpClientHandle handle);
		std::uint32_t* _find_pending_slot(const PeerAddr& peer);
		std::uint32_t* _find_connected_slot(const PeerAddr& peer);
		void _add_pending_slot(const PeerAddr& peer, std::uint32_t slotIndex);
		void _erase_pending_slot(const PeerAddr& peer);
		void _add_connected_slot(const PeerAddr& peer, std::uint32_t slotIndex);
		void _erase_connected_slot(const PeerAddr& peer);
		//释放一个udp客户端的kcp资源
		void _release_udp_client(UdpClient& client);
		//超时清理，待连接过期、已连接空闲踢出
		void _sweep_timeout();
		//回收主线程归还的接收内存
		void _drain_returned_buffer();
		//把主线程命令入队并唤醒网络线程
		void _post_command(MainThreadCommand* cmd);
		//网络线程处理主线程帧尾提交的发送队列
		void _drain_send_queue();
		//网络线程把主线程内存池缓冲归还给主线程，由主线程统一freePtr
		void _return_main_send_buffer(char* ptr);
		//主线程发送队列的udp发送完成回调（网络线程）
		static void _on_udp_send_req_done(uv_udp_send_t* req, int status);
		//通知start()网络线程初始化已完成
		void _notify_net_thread_init(bool ok);
		//生成32字节十六进制随机session
		std::string _generate_session();
		//生成进程内唯一的kcp conv
		std::uint32_t _generate_conv();
		//相对serverStartTime的毫秒时钟
		static std::int64_t _now_ms();
		//kcp底层发包回调
		static int _kcp_output_cb(const char* buf, int len, ikcpcb* kcp, void* user);
		//kcp flush 直接从发送块池申请输出缓冲，输出回调不再分配和拷贝
		static char* _kcp_output_buffer_alloc(int size, ikcpcb* kcp, void* user);

		//服务器启动时间us
		static std::chrono::steady_clock::time_point serverStartTime;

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


	
		//主线程持有，主线程发送数据临时发送队列，帧尾由subMitAllSendPackageToNetThread()提交
		std::vector<WriteRequest> mToSendPackageQueue;
		//网络线程待处理队列，主线程提交时整批交换内存，网络线程按批取走发送
		std::vector< WriteRequest> mSendingPackageQueue;
		std::mutex mSendQueueMutex;  //发送队列交换时的锁
		//网络线程正在发送的请求（保留到uv发送回调完成，保证udpReq地址稳定）
		std::vector<WriteRequest> mNetInFlightRequests;
		//本批被标记needFlush的已连接udp客户端，批处理后统一ikcp_flush
		std::vector<UdpClient*> mPendingFlushClients;
		size_t mNetPendingUdpSends = 0;     //在途的uv_udp_send数量
		bool mNetDrainingSendQueue = false; //防止发送循环重入
		//网络线程发送完成后归还的主线程内存池缓冲，主线程提交时统一freePtr
		std::vector<char*> mReturnedMainSendBuffers;
		std::mutex mReturnedMainSendBufferMutex;
		//int mLastToSendQueueLen;  //记录上一帧的对列大小预分配120%的容量，或者小于70%释放多余分配



		//网络线程产生的数据包，在主线程解析处理
		std::deque<NetPackage> mNetReceivePackageQueue;
		std::mutex mRecvQueueMutex;  //保护 mNetReceivePackageQueue
		//主线程用完归还的接收内存，由网络线程统一释放回内存池
		std::vector<char*> mReturnedBufferQueue;
		std::mutex mReturnedBufferMutex;  //保护 mReturnedBufferQueue
		
		//记录主线程的线程id，调试用，防止部分函数跨线程调用
		std::thread::id mainThreadId;

		//start()等待网络线程完成一次初始化，之后主线程可安全投递命令/uv_async_send
		std::mutex mInitMutex;
		std::condition_variable mInitCv;
		bool mNetThreadInited = false;
		bool mNetThreadInitOk = false;

		//监听端口，start()时写入，网络线程读取
		int mTcpPort = 3656;
		int mUdpPort = 5636;


		//不可在主线程访问，只能在Net线程访问
		//{
			uv_loop_t* m_loop = nullptr;
			uv_tcp_t m_tcp_socket;   //公网服务器客户端，处理下载等任务
			uv_udp_t m_udp_socket;   //公网服务器客户端，当p2p连接失败发送udp包给服务器做中转用
			uv_async_t m_async;  //主线程唤醒网络线程用
			uv_prepare_t m_prepare_t; //uv每次进入IO等待期执行回调
			uv_check_t m_check_t; //uv每次IO完成后执行回调
			uv_timer_t m_tick_timer;  //kcp与超时定时器


			//udp客户端槽位，std::deque保证地址稳定，kcp user直接指向槽内的UdpClient
			struct UdpClientSlot {
				UdpClient client;
				std::uint32_t generation = 0;
				bool inUse = false;
			};
			std::deque<UdpClientSlot> mClientSlots;
			std::vector<std::uint32_t> mFreeClientSlots;
			//IPv4地址(ip+port打包为64位) -> 槽位下标，最热路径用轻量key；IPv6保留PeerAddr表
			phmap::flat_hash_map<std::uint64_t, std::uint32_t> mPendingAddrV4;
			phmap::flat_hash_map<PeerAddr, std::uint32_t, PeerAddrHash, PeerAddrEqual> mPendingAddrV6;
			phmap::flat_hash_map<std::uint64_t, std::uint32_t> mConnectedAddrV4;
			phmap::flat_hash_map<PeerAddr, std::uint32_t, PeerAddrHash, PeerAddrEqual> mConnectedAddrV6;
			//session -> 对端地址，二次连接时用它定位待连接记录
			phmap::flat_hash_map<std::string, PeerAddr> mSessionToAddr;
			//phmap::parallel_flat_hash_map<int, int> m;//需要并发访问用parallel

			std::mt19937_64 mRandomEngine;  //session随机源，由系统CSPRNG播种
			std::atomic<std::uint32_t> mNextConv{ 1 };  //conv自增计数器，随机起点，保证进程内唯一

		//}

	
		

	};




}




#endif // #ifndef __NetAppManager_h_
