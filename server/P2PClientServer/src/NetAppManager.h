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
#include <cstdint>
#include <atomic>
#include <condition_variable>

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
#define HANDSHAKE_CHANNEL  0b00000001  //握手信道头，明文且不走kcp

#define RECV_BUFFER_SIZE 1408  //接收内存池单块大小，等于udp最大包长
#define SESSION_STRING_LEN 32  //session 十六进制字符串长度
#define HANDSHAKE_RETRY_INTERVAL 0.5f  //握手重发间隔，秒
#define HANDSHAKE_TIMEOUT 5.0f  //握手总超时，秒
#define HEARTBEAT_INTERVAL 3.0f  //心跳间隔，秒
#define NET_TICK_INTERVAL_MS 20  //网络线程定时器间隔


	//握手包结果码，必须和服务端保持一致
	enum class UdpConnectResult : std::uint8_t
	{
		OK = 0,
		SESSION_INVALID = 1,
		ADDR_MISMATCH = 2,
		SERVER_BUSY = 3,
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


	//kcp 的 user 数据，存放该连接的对端地址，给 output 回调回包用
	struct UdpKcpContext
	{
		PeerAddr addr;
	};

	//udp连接状态
	enum class UdpClientState : int
	{
		PENDING = 0,
		CONNECTED = 1,
	};

	struct UdpClient {
		UdpClient() {
			kcp = nullptr;
			timeoutTime = 0;
			clientData = nullptr;
			clinetState = (int)UdpClientState::PENDING;
			conv = 0;
		}

		//udp可靠发包用
		ikcpcb* kcp = nullptr;
		std::int64_t timeoutTime; //超时时间,收到服务端心跳包更新
		void* clientData;  //UdpKcpContext*
		//struct sockaddr clientAddr;  //sockaddr 仅能支持ipv4
		//支持保存ipv4/ipv6
		PeerAddr clientAddr;  //sockaddr 仅能支持ipv4
		int clinetState;
		std::string session;  //服务端下发的会话字符串
		std::uint32_t conv = 0;  //kcp 会话号，与服务端一致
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
		CMD_KCP_SEND,  //通过kcp发送可靠udp数据包
		CMD_P2P_SEND,	//通过p2p的udp socket向其它客户端发送数据
		CMD_UDP_CONNECT,	//发起udp连接握手
		CMD_UDP_DISCONNECT,	//主动断开udp连接或取消正在进行的握手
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
		MSG_C2S_UdpConnectVerify,  //客户端带上session发起二次连接
		MSG_S2C_UdpConnectSuccess, //服务端校验通过，正式接入并返回conv
		MSG_Heartbeat,  //心跳包
	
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
		//内存是否来自接收内存池，归还路径不同
		bool fromRecvPool = false;
	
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


	//一次分配的UDP发送包：命令头、uv发送请求、预留信道字节、消息号、payload 全部在同一块内存中
	//主线程调用 alloc_udp_packet 申请，直接往 payloadStart() 写数据，再调用 submit_udp_packet 提交
	struct UdpSendPacket
	{
		MainSendCommand cmd;   //位于头部偏移0，命令队列直接复用
		uv_udp_send_t req;     //异步udp发送请求
		unsigned int payloadLen = 0;  //payload长度
		unsigned int totalLen = 0;    //数据区总长度，包含1字节信道头和MessageId
		bool reliable = false;
		//数据区紧跟结构体之后：[data[0] 信道字节][MessageId][payload]
		char data[1];

		char* bodyStart() { return data + KCP_OUT_HEADER_SIZE; }  //[MessageId][payload]
		char* payloadStart() { return bodyStart() + sizeof(MessageId); }
	};

	//网络线程内部直接发送用的轻量块：uv请求 + 1字节信道头 + 数据体，一次分配
	struct UdpRawSendBlock
	{
		uv_udp_send_t req;
		char data[1];  //data[0]信道字节，data+1数据体
	};



	class NetAppManager
	{

	public:
		//必须是虚函数，否则子类不能正确析构
		virtual ~NetAppManager();
		static NetAppManager* getInstance();

	
		void net_thread_loop(NetAppManager* netMgr);

		void update(float dtime, void* data);

		bool start(int tcpPort, int udpPort);

		//主线程调用：发起udp连接握手，内部投递命令到网络线程执行，已连接时忽略
		void do_udp_connect();

		//主线程调用：主动断开udp连接并取消正在进行的握手
		void disconnect();

		//发送握手包，只能在网络线程调用
		void send_handshake(std::uint16_t msgId, std::uint32_t conv, const std::string& session);

		void stop();

		void send_text(const std::string& text);


		MainSendCommand* createMainSendCommand(MainCommandID id);

		void sendMainCommand(MainSendCommand* sendCmd);

		void send_tcp_data(const char* data, unsigned int dataLen, bool freeData = true);

		void send_udp_data(const char* data, unsigned int dataLen, bool realible = false, bool freeData = false);

		//主线程调用：申请一块已预留信道头和消息号的udp发送缓冲（一次分配）
		//返回nullptr表示长度超限；调用方往 payloadStart() 写 payloadLen 字节后调用 submit_udp_packet
		//reliable=true走kcp可靠信道，false走udp不可靠信道
		UdpSendPacket* alloc_udp_packet(unsigned int payloadLen, MessageId msgId = MessageId::MSG_NONE, bool reliable = false);
		//主线程调用：提交发送，缓冲所有权移交网络线程，发送或写入kcp后自动释放
		void submit_udp_packet(UdpSendPacket* packet);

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

		//解析并处理一个完整的udp数据报，data所有权移交给本函数
		void process_udp_packet(char* data, ssize_t nread, bool fromPool);
		//网络线程内部：申请一块预留信道头的发送块，往 data+KCP_OUT_HEADER_SIZE 写数据后提交
		UdpRawSendBlock* alloc_raw_udp_block(unsigned int payloadLen);
		void submit_raw_udp_block(UdpRawSendBlock* block, unsigned int payloadLen);
		//释放发送块（发送完成回调或发送失败时调用）
		void release_udp_packet(UdpSendPacket* packet);
		static void release_raw_udp_block(UdpRawSendBlock* block);
		static void _on_udp_packet_send_done(uv_udp_send_t* req, int status);
		static void _on_udp_raw_send_done(uv_udp_send_t* req, int status);


		void _on_timer(uv_timer_t* /*handle*/);

		//握手重试、kcp收发、心跳定时器
		void _on_udp_timer(uv_timer_t* /*handle*/);

		void _on_async_cmd(uv_async_t* h);

		void _close_all();

		//主线程把用完的接收缓冲归还内存池，主线程是池队列唯一生产者
		void return_recv_buffer(char* ptr);
		//网络线程内部回收接收缓冲，只进网络线程本地空闲表，不跨线程入队
		void recycle_recv_buffer(char* ptr);
		//网络线程执行：重置握手状态并发送首个连接包，已连接时忽略
		void _on_udp_connect();
		//网络线程执行：释放kcp连接并取消握手
		void _on_udp_disconnect();
		//处理服务端返回的握手回复，只能在网络线程调用
		void handle_handshake_reply(const char* data, ssize_t nread);
		//用服务端下发的conv创建kcp
		bool create_kcp(std::uint32_t conv, const std::string& session);
		//把kcp重组完成的数据全部投递给主线程
		void drain_kcp_recv();
		//kcp底层发包回调
		static int _kcp_output_cb(const char* buf, int len, ikcpcb* kcp, void* user);
		//通知start()网络线程初始化已完成
		void _notify_net_thread_init(bool ok);


	protected:
		

	private:
		NetAppManager();
		//唯一实例
		static NetAppManager* mInstance;

		std::thread* mNetThread = nullptr;
		//start()等待网络线程完成一次初始化，之后主线程可安全调用uv_async_send
		std::mutex mInitMutex;
		std::condition_variable mInitCv;
		bool mNetThreadInited = false;
		bool mNetThreadInitOk = false;
	

		//主线程发送数据的内存池，发送数据写入的内存从这申请，内存池队列，必须从网络线程初始化和入队
		moodycamel::ReaderWriterQueue<ShareMemoryData> mSendDataMemoryQueue;
		//主线程发送数据的内存池的基地址，默认初始化1M
		char* mSendDataMemory = nullptr;
		//网络线程发送的数据的队列，主线程入队，网络线程出队
		moodycamel::ReaderWriterQueue<MainSendCommand*> mSendCmdQueue;

		//UDP发送包回收队列：网络线程释放后归还，主线程复用（网络线程唯一生产者，主线程唯一消费者）
		moodycamel::ReaderWriterQueue<UdpSendPacket*> mReturnedSendPacketQueue;



		//接收数据的内存池队列：主线程是唯一生产者，网络线程是唯一消费者
		moodycamel::ReaderWriterQueue<ShareMemoryData> mRecvDataMemoryQueue;
		//无锁队列，网络线程产生的数据包，在主线程解析处理
		moodycamel::ReaderWriterQueue<NetPackage> mNetPackageQueue;





		//不可在主线程访问，只能在Net线程访问
		//{
			uv_loop_t* m_loop = nullptr;
			uv_tcp_t m_tcp_socket;   //公网服务器客户端，处理下载等任务
			uv_udp_t m_udp_socket;   //公网服务器客户端，当p2p连接失败发送udp包给服务器做中转用
			sockaddr_in m_server_addr{};      //tcp 服务器地址
			sockaddr_in m_server_udp_addr{};  //udp 服务器地址，端口和tcp不同
			uv_async_t m_async;
			uv_tty_t m_stdin_tty;
			uv_timer_t m_timer;      //tcp 连接超时保护
			uv_timer_t m_udp_timer;  //握手重试、kcp收发、心跳
			bool b_connected = false;
			bool stdin_is_tty = false;

			//udp 握手与连接状态
			bool bUdpConnected = false;
			int mHandshakePhase = 0;  //0未开始 1已发首个连接包 2已发二次连接包
			std::uint32_t mHandshakeSeq = 0;
			std::uint32_t mPendingConv = 0;
			std::string mPendingSession;
			float mHandshakeRetryTimer = 0.0f;
			float mHandshakeElapsed = 0.0f;
			float mHeartbeatTimer = 0.0f;
			float mTickElapsed = 0.0f;
			PeerAddr mServerPeerAddr{};  //udp 服务器的对端地址，也是已连接表的key
			//网络线程本地接收缓冲空闲表，只允许网络线程访问
			std::vector<char*> mLocalRecvBuffers;


			//等待连接的udp客户端
			std::vector<UdpClient> mToConnectUdpClient;
			//已经连接的udp客户端
			phmap::flat_hash_map<PeerAddr, UdpClient, PeerAddrHash, PeerAddrEqual> mConnectedUdpClient;

		//}

	
	};




}




#endif // #ifndef __NetAppManager_h_
