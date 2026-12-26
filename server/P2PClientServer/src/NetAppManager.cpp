/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:20:49
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:20:49
 */

//#include <cerrno>


#include "NetAppManager.h"
#include "TaskManager.h"
#include "EventManager.h"

#include <functional>
#include <cstddef>
#include <new>


namespace JXNet
{
	NetAppManager* NetAppManager::mInstance = nullptr;

	//UDP发送包内存池最多缓存的空闲块数量，超出直接释放
	static const unsigned int SEND_PACKET_POOL_MAX = 1024;

	//kcp segment 定长内存池
	//kcp 的所有内部申请都会走 ikcp_allocator 注册的钩子：segment之外还有kcpcb/buffer/acklist
	//按块大小区分：不大于最大分片块（IKCPSEG头 + mss）的统一从定长池分配，更大的回退malloc
	namespace
	{
		const std::uint32_t KCP_ALLOC_MAGIC_POOL = 0x4B43504Cu;    //"KCPL"
		const std::uint32_t KCP_ALLOC_MAGIC_MALLOC = 0x4B434D4Du;  //"KCPM"
		struct alignas(16) KcpAllocHeader
		{
			std::uint32_t magic;
			std::uint32_t reserved;
			std::uint64_t reserved2;
		};

		//kcp mss = mtu - IKCP_OVERHEAD(24)
		constexpr size_t KCP_OVERHEAD_SIZE = 24;
		constexpr size_t KCP_SEG_BLOCK_SIZE = sizeof(IKCPSEG) + (KCP_UDP_MTU - KCP_OVERHEAD_SIZE);
		constexpr size_t KCP_SEG_BLOCK_TOTAL = sizeof(KcpAllocHeader) + KCP_SEG_BLOCK_SIZE;
		constexpr size_t KCP_SEG_POOL_MAX = 2048;

		//kcp的分配和释放都发生在网络线程，空闲块表只允许网络线程访问
		std::vector<char*> gKcpSegmentFreeBlocks;

		void* kcp_pool_alloc(size_t size)
		{
			if (size > KCP_SEG_BLOCK_SIZE) {
				//kcp->buffer、扩容后的acklist等大块走系统malloc
				char* raw = static_cast<char*>(malloc(sizeof(KcpAllocHeader) + size));
				if (raw == nullptr)
					return nullptr;
				reinterpret_cast<KcpAllocHeader*>(raw)->magic = KCP_ALLOC_MAGIC_MALLOC;
				return raw + sizeof(KcpAllocHeader);
			}

			char* raw = nullptr;
			if (!gKcpSegmentFreeBlocks.empty()) {
				raw = gKcpSegmentFreeBlocks.back();
				gKcpSegmentFreeBlocks.pop_back();
			}
			else {
				raw = static_cast<char*>(malloc(KCP_SEG_BLOCK_TOTAL));
				if (raw == nullptr)
					return nullptr;
			}
			reinterpret_cast<KcpAllocHeader*>(raw)->magic = KCP_ALLOC_MAGIC_POOL;
			return raw + sizeof(KcpAllocHeader);
		}

		void kcp_pool_free(void* ptr)
		{
			if (ptr == nullptr)
				return;

			char* raw = static_cast<char*>(ptr) - sizeof(KcpAllocHeader);
			const std::uint32_t magic = reinterpret_cast<KcpAllocHeader*>(raw)->magic;
			if (magic == KCP_ALLOC_MAGIC_POOL && gKcpSegmentFreeBlocks.size() < KCP_SEG_POOL_MAX) {
				gKcpSegmentFreeBlocks.push_back(raw);
				return;
			}
			free(raw);
		}

		void kcp_pool_clear()
		{
			for (size_t i = 0; i < gKcpSegmentFreeBlocks.size(); i++) {
				free(gKcpSegmentFreeBlocks[i]);
			}
			gKcpSegmentFreeBlocks.clear();
		}
	}

    void alloc_tcp_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
        buf->base = static_cast<char*>(std::malloc(suggested_size));
        buf->len = static_cast<decltype(buf->len)>(suggested_size);
    }

    //udp分配的buff长度很小不足1500字节
    void alloc_udp_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
        /*buf->base = static_cast<char*>(std::malloc(suggested_size));
        buf->len = static_cast<decltype(buf->len)>(suggested_size);*/

        NetAppManager::getInstance()->_alloc_udp_buffer(handle, suggested_size, buf);
    }


    void on_connect(uv_connect_t* req, int status) {
        NetAppManager::getInstance()->_on_connect(req, status);
    }
    void on_timer(uv_timer_t* handle) {
        NetAppManager::getInstance()->_on_timer(handle);
    }
    void on_udp_timer(uv_timer_t* handle) {
        NetAppManager::getInstance()->_on_udp_timer(handle);
    }
    void on_stdin_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
        NetAppManager::getInstance()->_on_stdin_read(stream, nread, buf);
    }

    void on_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
        NetAppManager::getInstance()->_on_read(stream, nread, buf);
    }

    // 在网络线程执行主线程发过来的命令
    void on_async_cmd(uv_async_t* h) {
        NetAppManager::getInstance()->_on_async_cmd(h);
    }

    void on_tcp_send_done(uv_write_t* req, int status)
    {
        NetAppManager::getInstance()->_on_tcp_send_done(req, status);
    }

    void on_udp_send_done(uv_udp_send_t* req, int status)
    {
        NetAppManager::getInstance()->_on_udp_send_done(req, status);
    }

    //udp接受到数据回调addr表示对端地址
    void on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags)
    {
        NetAppManager::getInstance()->_on_udp_recv_cb(handle, nread, buf, addr, flags);
    }

    //udp 发送完成，释放数据缓冲与请求
    void on_udp_send_buffer_done(uv_udp_send_t* req, int status)
    {
        char* data = static_cast<char*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] udp send failed: %s\n", uv_strerror(status));
        }
        delete[] data;
        delete req;
    }
   

	NetAppManager::NetAppManager()
	{
	}

	NetAppManager::~NetAppManager()
	{
	
	}



	NetAppManager* NetAppManager::getInstance()
	{
		if (mInstance == NULL)
		{
			mInstance = new NetAppManager();
		}
		return mInstance;
	}

    void NetAppManager::net_thread_loop(NetAppManager* netMgr)
    {
        uv_loop_t* loop = uv_default_loop();
        m_loop = loop;

        //kcp 内部segment分配走定长内存池，大块分配回退malloc
        ikcp_allocator(kcp_pool_alloc, kcp_pool_free);

        uv_tcp_init(loop, &m_tcp_socket);
        uv_udp_init(loop, &m_udp_socket);

        sockaddr_in local_addr{};
        uv_ip4_addr("127.0.0.1", 0, &local_addr);    //本地端口填0，系统随机分配端口
        int len = sizeof(local_addr);

        uv_tcp_bind(&m_tcp_socket, reinterpret_cast<const sockaddr*>(&local_addr), 0);
        //获取刚才绑定的地址，得到系统分配的随机端口
        uv_tcp_getsockname(&m_tcp_socket, reinterpret_cast<sockaddr*>(&local_addr), &len);
        //udp绑定到同一个本地端口
        uv_udp_bind(&m_udp_socket, reinterpret_cast<const sockaddr*>(&local_addr), 0);
        //开始接收数据
        int r = uv_udp_recv_start(&m_udp_socket, alloc_udp_buffer, on_udp_recv_cb);
        if (r != 0) {
            std::fprintf(stderr, "[client] uv_udp_recv_start failed: %s\n", uv_strerror(r));
        }
        

        uv_ip4_addr("127.0.0.1", 3656, &m_server_addr);
        uv_ip4_addr("127.0.0.1", 5636, &m_server_udp_addr);

        //udp 服务器的对端地址，作为已连接表的key
        mServerPeerAddr.family = AF_INET;
        mServerPeerAddr.addr.v4 = m_server_udp_addr;

        uv_connect_t connect_req;
        r = uv_tcp_connect(&connect_req, &m_tcp_socket, reinterpret_cast<const sockaddr*>(&m_server_addr), on_connect);
        if (r != 0) {
            std::fprintf(stderr, "[client] uv_tcp_connect failed: %s\n", uv_strerror(r));
            //return false;
        }

        // 连接阶段的超时保护
        uv_timer_init(loop, &m_timer);
        uv_timer_start(&m_timer, on_timer, 5000, 0);

        //握手重试、kcp收发、心跳定时器
        uv_timer_init(loop, &m_udp_timer);
        uv_timer_start(&m_udp_timer, on_udp_timer, NET_TICK_INTERVAL_MS, NET_TICK_INTERVAL_MS);



        r = uv_async_init(loop, &m_async, on_async_cmd);
        if (r != 0) {
            std::fprintf(stderr, "[client] uv_async_init failed: %s\n", uv_strerror(r));
            _notify_net_thread_init(false);
            return;
        }

        //所有handle和uv_async都已初始化，通知start()返回，之后主线程可直接uv_async_send
        _notify_net_thread_init(true);

        //会阻塞进入网络事件循环，不占用cpu，内核事件驱动
        r = uv_run(loop, UV_RUN_DEFAULT);    //UV_RUN_ONCE  UV_RUN_NOWAIT


        int res = uv_loop_close(loop);
        if (res == UV_EBUSY) //没有关闭成功还有未释放的handle
        {
            fprintf(stderr, "[net] uv_loop_close failed: %s\n", uv_strerror(res));
            uv_print_all_handles(loop, stderr);   // Debug 下定位漏关的 handle
        }


        m_loop = nullptr;
    }



    void NetAppManager::update(float dtime, void* data)
    {
        handle_net_package();

    }

    bool NetAppManager::start(int tcpPort, int udpPort)
    {
        //接收缓冲按需分配：池空时先走非池malloc，用完由主线程入池复用，不再批量预填充
        if (!mNetThread)
        {
            {
                std::lock_guard<std::mutex> lk(mInitMutex);
                mNetThreadInited = false;
                mNetThreadInitOk = false;
            }
            mNetThread = new std::thread(std::bind(&NetAppManager::net_thread_loop, this, std::placeholders::_1), this);

            //只在这里等待一次网络线程初始化完成，之后主线程可直接uv_async_send唤醒
            std::unique_lock<std::mutex> lk(mInitMutex);
            mInitCv.wait(lk, [this] { return mNetThreadInited; });
            if (!mNetThreadInitOk)
                return false;
        }

        JXEngine::TaskManager::getInstance()->addTaskFunction(this, &NetAppManager::update);

        return true;
    }


    void NetAppManager::_notify_net_thread_init(bool ok)
    {
        {
            std::lock_guard<std::mutex> lk(mInitMutex);
            mNetThreadInitOk = ok;
            mNetThreadInited = true;
        }
        mInitCv.notify_one();
    }



    void NetAppManager::stop()
    {
        JXEngine::TaskManager::getInstance()->removeTaskFunction(this, &NetAppManager::update);

        MainSendCommand* cmd = new MainSendCommand();
        cmd->cmdId = MainCommandID::CMD_STOP;
        sendMainCommand(cmd);
    }




    void NetAppManager::_alloc_udp_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf)
    {
        ShareMemoryData shareData;
        if (mRecvDataMemoryQueue.try_dequeue<ShareMemoryData>(shareData))
        {
            //注意这里len可能小于suggested_size, 只能接收小于1400字节大小的udp包
            buf->base = shareData.memPtr;
            buf->len = shareData.dataLen;
            return;
        }

        //池子空了先复用网络线程本地回收的缓冲
        if (!mLocalRecvBuffers.empty())
        {
            buf->base = mLocalRecvBuffers.back();
            mLocalRecvBuffers.pop_back();
            buf->len = RECV_BUFFER_SIZE;
            return;
        }

        //本地也没有就按需走非池内存分配
        buf->base = static_cast<char*>(std::malloc(RECV_BUFFER_SIZE));
        buf->len = RECV_BUFFER_SIZE;
    }

    void NetAppManager::recycle_recv_buffer(char* ptr)
    {
        if (ptr == nullptr)
            return;

        mLocalRecvBuffers.push_back(ptr);
    }

    void NetAppManager::return_recv_buffer(char* ptr)
    {
        if (ptr == nullptr)
            return;

        ShareMemoryData memData;
        memData.memPtr = ptr;
        memData.dataLen = RECV_BUFFER_SIZE;
        mRecvDataMemoryQueue.enqueue(memData);
    }

    void NetAppManager::_on_connect(uv_connect_t* /*req*/, int status)
    {
        if (status < 0) {
            std::fprintf(stderr, "[client] connect 127.0.0.1:3656 failed: %s\n", uv_strerror(status));
            _close_all();
            return;
        }

        b_connected = true;
        uv_timer_stop(&m_timer);
        std::printf("[client] connected to 127.0.0.1:3656\n");
        uv_read_start(reinterpret_cast<uv_stream_t*>(&m_tcp_socket), alloc_tcp_buffer , on_read);


        if (uv_tty_init(m_loop, &m_stdin_tty, 0, 1) == 0) {
            stdin_is_tty = true;
            uv_tty_set_mode(&m_stdin_tty, UV_TTY_MODE_NORMAL);
            uv_read_start(reinterpret_cast<uv_stream_t*>(&m_stdin_tty), alloc_tcp_buffer, on_stdin_read);
            std::printf("[client] type a message and press Enter, 'quit' to exit\n");
        }
        else {
            // stdin 被重定向时无法使用 uv_tty，不再走控制台聊天演示
            stdin_is_tty = false;
        }
    }

    void NetAppManager::_on_tcp_send_done(uv_write_t* req, int status)
    {

        MainSendCommand* cmd = static_cast<MainSendCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_tcp_send_done() failed: %s\n", uv_strerror(status));
        }
        if (!cmd->bFreeData)
        {
            ShareMemoryData shareData{ cmd->data, cmd->totalLen };
            mSendDataMemoryQueue.enqueue(shareData);
        }

        delete cmd;
        delete req;
    }

    void NetAppManager::_on_udp_send_done(uv_udp_send_t* req, int status)
    {

        MainSendCommand* cmd = static_cast<MainSendCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_udp_send_done() failed: %s\n", uv_strerror(status));
        }

        if (!cmd->bFreeData)
        {
            ShareMemoryData shareData{ cmd->data, cmd->totalLen };
            mSendDataMemoryQueue.enqueue(shareData);
        }

        delete cmd;
        delete req;
    }


    void NetAppManager::_on_stdin_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf) 
    {
        if (nread > 0) {
            std::string line(buf->base, static_cast<size_t>(nread));
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                line.pop_back();
            }
            if (!line.empty()) {
                if (line == "quit" || line == "exit") {
                    _close_all();
                }
                else {
                    send_text(line + "\n");
                }
            }
        }
        else if (nread < 0) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_stdin_tty), nullptr);
        }

        //不再释放从内存池中复用
        std::free(buf->base);
        //NetPackage package(MessageId::MSG_NONE, buf->base, buf->len);
        //mNetPackageQueue.enqueue(package);  //通过构造一个数据包在主线程归还内存到内存池

    }

    void NetAppManager::_on_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf) {
        if (nread > 0) {
            std::string payload(buf->base, static_cast<size_t>(nread));
            std::printf("[client] recv: %s\n", payload.c_str());
        }
        else if (nread < 0) {
            if (nread != UV_EOF) {
                std::fprintf(stderr, "[client] read failed: %s\n", uv_strerror(static_cast<int>(nread)));
            }
            std::printf("[client] connection closed\n");
            _close_all();
        }
        //不再释放从内存池中复用
        //std::free(buf->base);
        NetPackage package(MessageId::MSG_NONE, buf->base, buf->len);
        mNetPackageQueue.enqueue(package);  //通过构造一个数据包在主线程归还内存到内存池

    }

    void NetAppManager::_on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* addr, unsigned flags)
    {
        char* base = buf->base;

        if (nread < 0) {
            if (nread != UV_EOF)
                fprintf(stderr, "recv error: %s\n", uv_strerror((int)nread));
            recycle_recv_buffer(base);
            return;
        }
        if (nread == 0 || base == nullptr) {
            //收包结束通知，直接归还
            recycle_recv_buffer(base);
            return;
        }
      
        if (flags & UV_UDP_PARTIAL) {
            fprintf(stderr, "truncated udp packet, drop\n");
            if (!(flags & UV_UDP_MMSG_CHUNK))
                recycle_recv_buffer(base);
            return;
        }

        if (flags & UV_UDP_MMSG_CHUNK) {
            //批量收包的单条报文，整块缓冲要等 MMSG_FREE 才能释放，这里必须拷贝一份
            char* copy = (char*)malloc((size_t)nread);
            if (copy != nullptr) {
                memcpy(copy, base, (size_t)nread);
                process_udp_packet(copy, nread, false);
            }
            return;
        }

        if (flags & UV_UDP_MMSG_FREE) {
            recycle_recv_buffer(base);
            return;
        }

        //普通单包，内存来自接收池，所有权交给 process_udp_packet
        process_udp_packet(base, nread, true);
    }


    void NetAppManager::process_udp_packet(char* data, ssize_t nread, bool fromPool)
    {
        if (nread < KCP_OUT_HEADER_SIZE) {
            if (fromPool) recycle_recv_buffer(data); else free(data);
            return;
        }

        const unsigned char channel = (unsigned char)data[0];

        //握手包：直接在网络线程处理，不经过主线程，避免状态跨线程
        if (channel == HANDSHAKE_CHANNEL) {
            handle_handshake_reply(data, nread);
            if (fromPool) recycle_recv_buffer(data); else free(data);
            return;
        }

        if (channel == RELIABLE_CHANNEL) {
            auto itr = mConnectedUdpClient.find(mServerPeerAddr);
            if (itr != mConnectedUdpClient.end() && itr->second.kcp != nullptr
                && nread > KCP_OUT_HEADER_SIZE) {
                ikcp_input(itr->second.kcp, data + KCP_OUT_HEADER_SIZE, (long)(nread - KCP_OUT_HEADER_SIZE));
            }
            if (fromPool) recycle_recv_buffer(data); else free(data);
            drain_kcp_recv();
            return;
        }

        if (channel == UN_RELIABLE_CHANNEL) {
            if (nread < KCP_OUT_HEADER_SIZE + (ssize_t)sizeof(MessageId)) {
                if (fromPool) recycle_recv_buffer(data); else free(data);
                return;
            }

            //数据体前2字节是消息号，交给主线程按消息分发
            NetPackage package(MessageId::MSG_NONE, data, (unsigned int)nread);
            package.msgId = *(const MessageId*)(data + KCP_OUT_HEADER_SIZE);
            package.pDataStart = data + KCP_OUT_HEADER_SIZE;
            package.dataLen = (unsigned short)(nread - KCP_OUT_HEADER_SIZE);
            package.fromRecvPool = fromPool;
            mNetPackageQueue.enqueue(package);
            return;
        }

        printf("error udp recv channel :%d\n", channel);
        if (fromPool) recycle_recv_buffer(data); else free(data);
    }


    void NetAppManager::handle_handshake_reply(const char* data, ssize_t nread)
    {
        if (nread < (ssize_t)HANDSHAKE_PACKET_SIZE)
            return;

        const UdpHandshake* hs = reinterpret_cast<const UdpHandshake*>(data + KCP_OUT_HEADER_SIZE);
        const MessageId msgId = (MessageId)hs->msgId;

        if (msgId == MessageId::MSG_S2C_UdpConnect) {
            if (hs->result == (std::uint8_t)UdpConnectResult::SERVER_BUSY) {
                printf("[client] server busy, retry later\n");
                return;
            }
            if (hs->result != (std::uint8_t)UdpConnectResult::OK) {
                printf("[client] udp connect failed, result=%d\n", (int)hs->result);
                return;
            }
            if (bUdpConnected)
                return;

            //拿到session后立刻发二次连接，服务端校验通过才正式接入
            mPendingSession.assign(hs->session, SESSION_STRING_LEN);
            mPendingConv = hs->conv;
            mHandshakePhase = 2;
            mHandshakeElapsed = 0.0f;
            mHandshakeRetryTimer = 0.0f;  //刚刚发过，重发计时从0开始

            printf("[client] got session=%s conv=%u, send verify\n", mPendingSession.c_str(), mPendingConv);
            send_handshake((std::uint16_t)MessageId::MSG_C2S_UdpConnectVerify, mPendingConv, mPendingSession);
            return;
        }

        if (msgId == MessageId::MSG_S2C_UdpConnectSuccess) {
            if (hs->result == (std::uint8_t)UdpConnectResult::SESSION_INVALID
                || hs->result == (std::uint8_t)UdpConnectResult::ADDR_MISMATCH) {
                printf("[client] udp connect rejected, result=%d, restart handshake\n", (int)hs->result);
                mPendingSession.clear();
                mPendingConv = 0;
                mHandshakeElapsed = 0.0f;
                //回到首个连接包阶段，下一个tick立刻重新发起
                mHandshakePhase = 1;
                mHandshakeRetryTimer = HANDSHAKE_RETRY_INTERVAL;
                return;
            }
            if (hs->result != (std::uint8_t)UdpConnectResult::OK)
                return;

            if (bUdpConnected) {
                //服务端已经知道我们，重复的成功包直接忽略
                return;
            }

            std::string session(hs->session, SESSION_STRING_LEN);
            if (!create_kcp(hs->conv, session)) {
                printf("[client] create kcp failed\n");
                return;
            }

            bUdpConnected = true;
            mHandshakePhase = 0;
            mPendingSession.clear();
            mPendingConv = 0;
            mHeartbeatTimer = 0.0f;
            uv_timer_stop(&m_timer);
            printf("[client] udp connected, conv=%u session=%s\n", hs->conv, session.c_str());
            return;
        }
    }


    bool NetAppManager::create_kcp(std::uint32_t conv, const std::string& session)
    {
        auto itr = mConnectedUdpClient.find(mServerPeerAddr);
        if (itr != mConnectedUdpClient.end())
            return true;

        UdpKcpContext* kcpCtx = new UdpKcpContext();
        kcpCtx->addr = mServerPeerAddr;

        ikcpcb* kcp = ikcp_create(conv, kcpCtx);
        if (kcp == nullptr) {
            delete kcpCtx;
            return false;
        }
        kcp->output = &NetAppManager::_kcp_output_cb;
        ikcp_nodelay(kcp, 1, 10, 2, 1);
        ikcp_wndsize(kcp, 256, 256);
        ikcp_setmtu(kcp, KCP_UDP_MTU);

        UdpClient client;
        client.kcp = kcp;
        client.clientData = kcpCtx;
        client.clientAddr = mServerPeerAddr;
        client.clinetState = (int)UdpClientState::CONNECTED;
        client.conv = conv;
        client.session = session;

        mConnectedUdpClient[mServerPeerAddr] = client;
        return true;
    }


    void NetAppManager::drain_kcp_recv()
    {
        auto itr = mConnectedUdpClient.find(mServerPeerAddr);
        if (itr == mConnectedUdpClient.end() || itr->second.kcp == nullptr)
            return;

        while (true) {
            int size = ikcp_peeksize(itr->second.kcp);
            if (size <= 0)
                break;

            //消息长度在池块大小内走固定池，否则只能malloc
            const bool fromPool = (size <= (int)RECV_BUFFER_SIZE);
            char* recvBuf = nullptr;
            int bufCap = size;

            if (fromPool) {
                ShareMemoryData shareData;
                if (mRecvDataMemoryQueue.try_dequeue<ShareMemoryData>(shareData)) {
                    recvBuf = shareData.memPtr;
                }
                else if (!mLocalRecvBuffers.empty()) {
                    recvBuf = mLocalRecvBuffers.back();
                    mLocalRecvBuffers.pop_back();
                }
                else {
                    recvBuf = (char*)malloc(RECV_BUFFER_SIZE);
                }
                bufCap = RECV_BUFFER_SIZE;
            }
            else {
                recvBuf = (char*)malloc((size_t)size);
            }

            if (recvBuf == nullptr)
                break;

            int readLen = ikcp_recv(itr->second.kcp, recvBuf, bufCap);
            if (readLen <= 0) {
                if (fromPool) recycle_recv_buffer(recvBuf); else free(recvBuf);
                break;
            }

            //不足一个消息号长度的非法包，直接丢弃并回收内存
            if (readLen < (int)sizeof(MessageId)) {
                if (fromPool) recycle_recv_buffer(recvBuf); else free(recvBuf);
                continue;
            }

            NetPackage package(MessageId::MSG_NONE, recvBuf, (unsigned int)readLen);
            package.msgId = *(const MessageId*)recvBuf;
            package.pDataStart = recvBuf;
            package.dataLen = (unsigned short)readLen;
            //池块(含池空时的1408兜底malloc)由主线程用完归还入池，超长malloc块由主线程释放
            package.fromRecvPool = fromPool;
            mNetPackageQueue.enqueue(package);
        }
    }


    void NetAppManager::send_handshake(std::uint16_t msgId, std::uint32_t conv, const std::string& session)
    {
        UdpRawSendBlock* block = alloc_raw_udp_block((unsigned int)sizeof(UdpHandshake));
        if (block == nullptr)
            return;

        block->data[0] = (char)HANDSHAKE_CHANNEL;
        UdpHandshake* hs = reinterpret_cast<UdpHandshake*>(block->data + KCP_OUT_HEADER_SIZE);
        *hs = UdpHandshake{};
        hs->msgId = msgId;
        hs->seq = mHandshakeSeq;
        hs->conv = conv;
        hs->result = (std::uint8_t)UdpConnectResult::OK;
        if (!session.empty())
            memcpy(hs->session, session.data(), session.size() > SESSION_STRING_LEN ? SESSION_STRING_LEN : session.size());

        submit_raw_udp_block(block, (unsigned int)sizeof(UdpHandshake));
    }


    UdpRawSendBlock* NetAppManager::alloc_raw_udp_block(unsigned int payloadLen)
    {
        if (payloadLen + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE)
            return nullptr;

        char* raw = (char*)::operator new(sizeof(UdpRawSendBlock) + payloadLen);
        return new (raw) UdpRawSendBlock();
    }


    void NetAppManager::submit_raw_udp_block(UdpRawSendBlock* block, unsigned int payloadLen)
    {
        if (block == nullptr)
            return;

        uv_buf_t buf = uv_buf_init(block->data, payloadLen + KCP_OUT_HEADER_SIZE);
        int r = uv_udp_send(&block->req, &m_udp_socket, &buf, 1
            , reinterpret_cast<const sockaddr*>(&m_server_udp_addr), _on_udp_raw_send_done);
        if (r != 0) {
            std::fprintf(stderr, "[client] udp send failed: %s\n", uv_strerror(r));
            release_raw_udp_block(block);
        }
    }


    void NetAppManager::release_raw_udp_block(UdpRawSendBlock* block)
    {
        if (block == nullptr)
            return;
        block->~UdpRawSendBlock();
        ::operator delete(block);
    }


    void NetAppManager::_on_udp_raw_send_done(uv_udp_send_t* req, int status)
    {
        if (status < 0) {
            std::fprintf(stderr, "[client] udp send failed: %s\n", uv_strerror(status));
        }
        UdpRawSendBlock* block = reinterpret_cast<UdpRawSendBlock*>(
            reinterpret_cast<char*>(req) - offsetof(UdpRawSendBlock, req));
        release_raw_udp_block(block);
    }


    int NetAppManager::_kcp_output_cb(const char* buf, int len, ikcpcb* kcp, void* user)
    {
        if (user == nullptr || len <= 0 || len + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE)
            return -1;

        //一次分配：请求、预留信道头和数据体在同一个块里，只需把kcp分片拷贝一次
        NetAppManager* mgr = getInstance();
        UdpRawSendBlock* block = mgr->alloc_raw_udp_block((unsigned int)len);
        if (block == nullptr)
            return -1;

        block->data[0] = (char)RELIABLE_CHANNEL;
        memcpy(block->data + KCP_OUT_HEADER_SIZE, buf, (size_t)len);
        mgr->submit_raw_udp_block(block, (unsigned int)len);
        return 0;
    }


    void NetAppManager::_on_udp_timer(uv_timer_t* /*handle*/)
    {
        if (!bUdpConnected) {
            mHandshakeElapsed += NET_TICK_INTERVAL_MS / 1000.0f;
            mHandshakeRetryTimer += NET_TICK_INTERVAL_MS / 1000.0f;

            if (mHandshakeElapsed >= HANDSHAKE_TIMEOUT) {
                printf("error:udp connect failed, timeout\n");
                uv_timer_stop(&m_udp_timer);
                return;
            }

            if (mHandshakeRetryTimer < HANDSHAKE_RETRY_INTERVAL)
                return;

            mHandshakeRetryTimer = 0.0f;
            if (mHandshakePhase == 1) {
                //首个连接包没等到回包，换序号重发；服务端对同地址请求是幂等的
                mHandshakeSeq++;
                send_handshake((std::uint16_t)MessageId::MSG_C2S_UdpConnect, 0, std::string());
            }
            else if (mHandshakePhase == 2 && !mPendingSession.empty()) {
                //还没等到成功回包，重发二次连接
                send_handshake((std::uint16_t)MessageId::MSG_C2S_UdpConnectVerify, mPendingConv, mPendingSession);
            }
            return;
        }

        //连接成功之后：驱动kcp收发 + 定时心跳
        const IUINT32 now = (IUINT32)uv_now(m_loop);
        auto itr = mConnectedUdpClient.find(mServerPeerAddr);
        if (itr != mConnectedUdpClient.end() && itr->second.kcp != nullptr) {
            ikcp_update(itr->second.kcp, now);
            ikcp_flush(itr->second.kcp);
        }

        mHeartbeatTimer += NET_TICK_INTERVAL_MS / 1000.0f;
        if (mHeartbeatTimer >= HEARTBEAT_INTERVAL) {
            mHeartbeatTimer = 0.0f;

            UdpRawSendBlock* block = alloc_raw_udp_block((unsigned int)sizeof(MessageId));
            if (block != nullptr) {
                block->data[0] = (char)UN_RELIABLE_CHANNEL;
                MessageId msgId = MessageId::MSG_Heartbeat;
                memcpy(block->data + KCP_OUT_HEADER_SIZE, &msgId, sizeof(msgId));
                submit_raw_udp_block(block, (unsigned int)sizeof(MessageId));
            }
        }
    }

    void NetAppManager::_on_timer(uv_timer_t* /*handle*/) {
        if (!b_connected) {
            std::fprintf(stderr, "[client] connect timeout\n");
        }
        else {
            std::printf("[client] communication finished\n");
        }
        _close_all();
    }




    void on_write_done(uv_write_t* req, int status)
    {
        WriteRequest* wr = static_cast<WriteRequest*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] write failed: %s\n", uv_strerror(status));
        }
        delete wr;
    }

    void NetAppManager::send_text(const std::string& text) 
    {
        WriteRequest* wr = new WriteRequest();
        wr->data = text;
        wr->req.data = wr;

        uv_buf_t buf = uv_buf_init(&wr->data[0], static_cast<unsigned int>(wr->data.size()));
        int r = uv_write(&wr->req, reinterpret_cast<uv_stream_t*>(&m_tcp_socket), &buf, 1, on_write_done);
        if (r != 0) {
            std::fprintf(stderr, "[client] uv_write failed: %s\n", uv_strerror(r));
            delete wr;
        }
        
    }

    MainSendCommand* NetAppManager::createMainSendCommand(MainCommandID id)
    {
        MainSendCommand* cmd = new MainSendCommand();
        
        ShareMemoryData memoryData;
        if (mSendDataMemoryQueue.try_dequeue(memoryData))
        {
            cmd->bFreeData = false;
            cmd->data = memoryData.memPtr;
            cmd->dataLen = memoryData.dataLen;
            cmd->cmdId = id;
            return cmd;
        }
        else
        {
            cmd->dataLen = 1472;
            cmd->data = new char[cmd->dataLen];
            cmd->bFreeData = true;
            cmd->cmdId = id;
            return cmd;
        }


        return nullptr;
    }

    void NetAppManager::sendMainCommand(MainSendCommand* sendCmd)
    {
        mSendCmdQueue.enqueue(sendCmd);
      
        //唤醒网络线程
        int r = uv_async_send(&m_async);
        assert(r == 0);
    }

    void NetAppManager::send_tcp_data(const char* data, unsigned int dataLen, bool freeData /*= true*/)
    {
        //std::lock_guard<std::mutex> lockguard(mCommadMutex);
       
        JXNet::MainSendCommand* cmd = new JXNet::MainSendCommand();
        cmd->data = (char*)data;
        cmd->dataLen = dataLen;
        cmd->cmdId = JXNet::MainCommandID::CMD_TCP_SEND;
        cmd->bFreeData = freeData;

        mSendCmdQueue.enqueue(cmd);
    
        //唤醒网络线程
        int r = uv_async_send(&m_async);
        assert(r == 0);
    }


    void NetAppManager::send_udp_data(const char* data, unsigned int dataLen, bool realible, bool freeData)
    {
        if (data == nullptr || dataLen == 0)
            return;

        //兼容旧接口：拷贝调用方数据到发送包，freeData为true时顺带释放调用方内存
        UdpSendPacket* packet = alloc_udp_packet(dataLen, MessageId::MSG_NONE, realible);
        if (packet == nullptr)
            return;
        memcpy(packet->payloadStart(), data, dataLen);
        if (freeData)
            delete[] const_cast<char*>(data);

        submit_udp_packet(packet);
    }


    UdpSendPacket* NetAppManager::alloc_udp_packet(unsigned int payloadLen, MessageId msgId, bool reliable)
    {
        //不可靠信道：[1字节信道][MessageId][payload] <= MAX_PACKET_SIZE
        //可靠信道：[MessageId][payload] 作为一条kcp消息，长度不超过KCP_UDP_MTU，保证接收端能放进固定池
        const unsigned int headerLen = KCP_OUT_HEADER_SIZE + (unsigned int)sizeof(MessageId);
        const unsigned int totalLen = headerLen + payloadLen;
        if (reliable) {
            if (totalLen - KCP_OUT_HEADER_SIZE > KCP_UDP_MTU)
                return nullptr;
        }
        else {
            if (totalLen > MAX_PACKET_SIZE)
                return nullptr;
        }

        //优先复用网络线程归还的池块，池空时按需分配固定大小块（能装下MAX_PACKET_SIZE）
        UdpSendPacket* packet = nullptr;
        if (!mReturnedSendPacketQueue.try_dequeue(packet)) {
            char* raw = (char*)::operator new(sizeof(UdpSendPacket) + MAX_PACKET_SIZE);
            packet = new (raw) UdpSendPacket();
        }

        packet->cmd.cmdId = reliable ? MainCommandID::CMD_KCP_SEND : MainCommandID::CMD_UDP_SEND;
        packet->cmd.data = nullptr;      //数据区在包内部，不属于MainSendCommand释放
        packet->cmd.dataLen = totalLen;
        packet->cmd.totalLen = totalLen;
        packet->cmd.bFreeData = false;
        packet->req.data = nullptr;

        packet->payloadLen = payloadLen;
        packet->totalLen = totalLen;
        packet->reliable = reliable;

        //一次性把信道字节和消息号写到包内预留位置，调用方只需要写payload
        packet->data[0] = (char)(reliable ? RELIABLE_CHANNEL : UN_RELIABLE_CHANNEL);
        memcpy(packet->bodyStart(), &msgId, sizeof(MessageId));
        return packet;
    }


    void NetAppManager::submit_udp_packet(UdpSendPacket* packet)
    {
        if (packet == nullptr)
            return;

        mSendCmdQueue.enqueue(&packet->cmd);
        int r = uv_async_send(&m_async);
        assert(r == 0);
    }


    void NetAppManager::release_udp_packet(UdpSendPacket* packet)
    {
        if (packet == nullptr)
            return;

        //网络线程归还发送包给主线程复用，池满则直接释放
        if (mReturnedSendPacketQueue.size_approx() < SEND_PACKET_POOL_MAX) {
            mReturnedSendPacketQueue.enqueue(packet);
        }
        else {
            packet->~UdpSendPacket();
            ::operator delete(packet);
        }
    }


    void NetAppManager::_on_udp_packet_send_done(uv_udp_send_t* req, int status)
    {
        if (status < 0) {
            std::fprintf(stderr, "[client] udp send failed: %s\n", uv_strerror(status));
        }
        UdpSendPacket* packet = reinterpret_cast<UdpSendPacket*>(
            reinterpret_cast<char*>(req) - offsetof(UdpSendPacket, req));
        getInstance()->release_udp_packet(packet);
    }

    void NetAppManager::handle_net_package()
    {

        NetPackage package(MessageId::MSG_NONE, nullptr, 0);
        while (mNetPackageQueue.try_dequeue(package))
        {
            if (package.msgId != MessageId::MSG_NONE && package.msgId != MessageId::MSG_Heartbeat)
            {
                assert((int)package.msgId < 65535 && "error: msgId invalide!");
                //网络消息分发出去做解析处理
                JXEngine::EventManager::getInstance()->emitEvent((int)package.msgId, &package, JXEngine::EventManager::EmitImmediately);
            }

            //网络包处理完成之后内存回收，接收池的还池，kcp重组的直接释放
            if (package.fromRecvPool)
                return_recv_buffer(package.pPoolPtr);
            else if (package.pPoolPtr != nullptr)
                free(package.pPoolPtr);
        }

    }

    void NetAppManager::_on_async_cmd(uv_async_t* h)
    {

        MainSendCommand* cmd = nullptr;
        while (mSendCmdQueue.try_dequeue(cmd))
        {
            switch (cmd->cmdId)
            {
                case MainCommandID::CMD_TCP_SEND:
                {
                    if (cmd->dataLen == 0 || cmd->data == nullptr)
                        break;
                    uv_write_t* req = new uv_write_t();
                    req->data = cmd;
                    uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                    int r = uv_write(req, reinterpret_cast<uv_stream_t*>(&m_tcp_socket), &buf, 1, on_tcp_send_done);
                    if (r != 0) {
                        std::fprintf(stderr, "[client] uv_write failed: %s\n", uv_strerror(r));
                        delete cmd;
                    }
                    break;
                }
                case MainCommandID::CMD_UDP_SEND:
                {
                    //发送包一次分配完成，这里零分配零拷贝，直接uv_udp_send
                    UdpSendPacket* packet = reinterpret_cast<UdpSendPacket*>(
                        reinterpret_cast<char*>(cmd) - offsetof(UdpSendPacket, cmd));
                    if (!bUdpConnected) {
                        release_udp_packet(packet);
                        break;
                    }

                    uv_buf_t buf = uv_buf_init(packet->data, packet->totalLen);
                    int r = uv_udp_send(&packet->req, &m_udp_socket, &buf, 1
                        , reinterpret_cast<const sockaddr*>(&m_server_udp_addr), _on_udp_packet_send_done);
                    if (r != 0) {
                        std::fprintf(stderr, "[client] CMD_UDP_SEND failed: %s\n", uv_strerror(r));
                        release_udp_packet(packet);
                    }
                    break;
                }
                case MainCommandID::CMD_KCP_SEND:
                {
                    UdpSendPacket* packet = reinterpret_cast<UdpSendPacket*>(
                        reinterpret_cast<char*>(cmd) - offsetof(UdpSendPacket, cmd));
                    if (bUdpConnected) {
                        auto itr = mConnectedUdpClient.find(mServerPeerAddr);
                        if (itr != mConnectedUdpClient.end() && itr->second.kcp != nullptr) {
                            //可靠信道数据体为[MessageId][payload]，ikcp_send会同步拷贝进kcp分片缓冲
                            const int bodyLen = (int)packet->totalLen - KCP_OUT_HEADER_SIZE;
                            int r = ikcp_send(itr->second.kcp, packet->bodyStart(), bodyLen);
                            if (r < 0)
                                std::fprintf(stderr, "[client] ikcp_send failed: %d\n", r);
                            else
                                ikcp_flush(itr->second.kcp);
                        }
                    }
                    //ikcp_send已拷贝完成（或未连接/发送失败），发送包立即释放
                    release_udp_packet(packet);
                    break;
                }

                case MainCommandID::CMD_P2P_SEND:
                {
                    break;
                }
                case MainCommandID::CMD_UDP_CONNECT:
                {
                    _on_udp_connect();
                    delete cmd;
                    break;
                }
                case MainCommandID::CMD_UDP_DISCONNECT:
                {
                    _on_udp_disconnect();
                    delete cmd;
                    break;
                }
                case MainCommandID::CMD_STOP:
                {
                    _close_all();
                    break;
                }
                default:
                    break;
            }
        }

       
    }

    void NetAppManager::do_udp_connect()
    {
        //主线程入口：投递命令给网络线程，由网络线程执行实际的握手
        MainSendCommand* cmd = new MainSendCommand();
        cmd->cmdId = MainCommandID::CMD_UDP_CONNECT;
        mSendCmdQueue.enqueue(cmd);

        int r = uv_async_send(&m_async);
        assert(r == 0);
    }

    void NetAppManager::disconnect()
    {
        //主线程入口：投递断开命令给网络线程执行
        MainSendCommand* cmd = new MainSendCommand();
        cmd->cmdId = MainCommandID::CMD_UDP_DISCONNECT;
        mSendCmdQueue.enqueue(cmd);

        int r = uv_async_send(&m_async);
        assert(r == 0);
    }

    void NetAppManager::_on_udp_connect()
    {
        //已经连接成功时忽略重复的连接请求，避免做无意义的重连
        if (bUdpConnected)
            return;

        //清空握手状态，后续由 _on_udp_timer 负责重发
        mPendingSession.clear();
        mPendingConv = 0;
        mHandshakeElapsed = 0.0f;
        mHandshakeRetryTimer = 0.0f;  //刚刚发过，重发计时从0开始
        mHeartbeatTimer = 0.0f;
        mHandshakePhase = 1;

        //握手超时会停止定时器，重新发起连接时必须重新启动
        uv_timer_start(&m_udp_timer, on_udp_timer, NET_TICK_INTERVAL_MS, NET_TICK_INTERVAL_MS);

        mHandshakeSeq++;
        send_handshake((std::uint16_t)MessageId::MSG_C2S_UdpConnect, 0, std::string());
    }

    void NetAppManager::_on_udp_disconnect()
    {
        //释放已连接的kcp资源
        for (auto itr = mConnectedUdpClient.begin(); itr != mConnectedUdpClient.end(); ++itr)
        {
            if (itr->second.kcp != nullptr)
            {
                ikcp_release(itr->second.kcp);
                itr->second.kcp = nullptr;
            }
            if (itr->second.clientData != nullptr)
            {
                delete reinterpret_cast<UdpKcpContext*>(itr->second.clientData);
                itr->second.clientData = nullptr;
            }
        }
        mConnectedUdpClient.clear();

        //同时取消正在进行的握手
        bUdpConnected = false;
        mPendingSession.clear();
        mPendingConv = 0;
        mHandshakeElapsed = 0.0f;
        mHandshakeRetryTimer = 0.0f;
        mHeartbeatTimer = 0.0f;
        mHandshakePhase = 0;

        //断开后本端不再主动发包，停掉定时器；下次 do_udp_connect 会重新启动
        uv_timer_stop(&m_udp_timer);
    }






    void NetAppManager::_close_all()
    {
        //tcp socket停止接收数据
        uv_read_stop(reinterpret_cast<uv_stream_t*>(&m_tcp_socket));
        //udp socket停止接收数据
        uv_udp_recv_stop(&m_udp_socket);

        //释放kcp
        for (auto itr = mConnectedUdpClient.begin(); itr != mConnectedUdpClient.end(); ++itr) {
            if (itr->second.kcp != nullptr) {
                ikcp_release(itr->second.kcp);
                itr->second.kcp = nullptr;
            }
            if (itr->second.clientData != nullptr) {
                delete reinterpret_cast<UdpKcpContext*>(itr->second.clientData);
                itr->second.clientData = nullptr;
            }
        }
        mConnectedUdpClient.clear();

        //释放网络线程本地回收的接收缓冲
        for (size_t i = 0; i < mLocalRecvBuffers.size(); i++)
        {
            free(mLocalRecvBuffers[i]);
        }
        mLocalRecvBuffers.clear();

        //释放UDP发送包回收队列缓存
        {
            UdpSendPacket* packet = nullptr;
            while (mReturnedSendPacketQueue.try_dequeue(packet)) {
                packet->~UdpSendPacket();
                ::operator delete(packet);
            }
        }

        //kcp都已释放，清空segment内存池
        kcp_pool_clear();

        if (stdin_is_tty && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_stdin_tty))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_stdin_tty), nullptr);
        }
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_timer))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_timer), nullptr);
        }
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_udp_timer))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_udp_timer), nullptr);
        }
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_tcp_socket))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_tcp_socket), nullptr);
        }
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_udp_socket))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_udp_socket), nullptr);
        }

        //会让uv_run()返回
        uv_stop(m_loop);

    }


    //------------------------------- MainSendCommand---------------------//
    MainSendCommand::MainSendCommand() : cmdId(MainCommandID::CMD_NONE)
    {

    }
    MainSendCommand::~MainSendCommand()
    {
        if (data != nullptr && bFreeData)
        {
            delete[] data;
        }
    }


    NetPackage::NetPackage(char* poolPtr, unsigned int len) : pPoolPtr(poolPtr)
        ,totalLen(len)
    {
    
        constexpr size_t header_size = sizeof(MessageId) + sizeof(unsigned int) + sizeof(unsigned int);
        //合法数据包
        if (totalLen >= header_size)
        {
            msgId = *(MessageId*)poolPtr;
            poolPtr += sizeof(MessageId);
            pkgId = *(unsigned int*)poolPtr;
            poolPtr += sizeof(unsigned int);
            sendTick = *(unsigned int*)poolPtr;
            poolPtr += sizeof(unsigned int);
            pDataStart = poolPtr;
            dataLen = len - header_size;

        }
        else //不合法数据包
        {
            if (totalLen >= sizeof(MessageId))
            {
                msgId = *(MessageId*)poolPtr;
                poolPtr += sizeof(MessageId);
                pDataStart = poolPtr;
                dataLen = len - sizeof(MessageId);
            }
            else
            {
                msgId = MessageId::MSG_NONE;
                pDataStart = poolPtr;
                dataLen = len;
            }
        }
            
    }

    NetPackage::NetPackage(MessageId id, char* poolPtr, unsigned int len)
    {
        msgId = id;
        pPoolPtr = poolPtr;
        totalLen = len;
        pDataStart = poolPtr;
        dataLen = len;
    }

    NetPackage::~NetPackage()
    {
        //不用释放内存，从内存池释放
    }


} //namespace JXNet

