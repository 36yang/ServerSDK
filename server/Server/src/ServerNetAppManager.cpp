/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:20:49
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:20:49
 */

//#include <cerrno>


#include "ServerNetAppManager.h"
#include "TaskManager.h"

#include <functional>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")









namespace JXNet
{
	ServerNetAppManager* ServerNetAppManager::mInstance = nullptr;
    std::chrono::steady_clock::time_point ServerNetAppManager::serverStartTime;

    //inline bool operator==(const JXNet::PeerAddr& a, const JXNet::PeerAddr& b)
    //{
    //    if (a.family != b.family)
    //        return false;

    //    if (a.family == AF_INET)
    //    {
    //        return a.addr.v4.sin_addr.s_addr == b.addr.v4.sin_addr.s_addr
    //            && a.addr.v4.sin_port == b.addr.v4.sin_port;
    //    }
    //    else if (a.family == AF_INET6)
    //    {
    //        // 需要 flowinfo 就加上：a.addr.v6.sin6_flowinfo == b.addr.v6.sin6_flowinfo
    //        return a.addr.v6.sin6_scope_id == b.addr.v6.sin6_scope_id
    //            && a.addr.v6.sin6_port == b.addr.v6.sin6_port
    //            && memcmp(&a.addr.v6.sin6_addr, &b.addr.v6.sin6_addr, sizeof(in6_addr)) == 0;
    //    }
    //    return false;
    //}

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

    //udp发送块：uv_udp_send_t请求和数据同一块分配，block->data[0]固定留给信道头
    //服务端所有udp发送都在网络线程，空闲块表只允许网络线程访问
    struct UdpSendBlock
    {
        uv_udp_send_t req;
        char data[MAX_PACKET_SIZE];
    };

    static const size_t UDP_SEND_BLOCK_POOL_MAX = 1024;
    static std::vector<UdpSendBlock*> gUdpSendBlockFreeList;

    static UdpSendBlock* alloc_udp_send_block()
    {
        if (!gUdpSendBlockFreeList.empty()) {
            UdpSendBlock* block = gUdpSendBlockFreeList.back();
            gUdpSendBlockFreeList.pop_back();
            return block;
        }
        return new UdpSendBlock();
    }

    static void release_udp_send_block(UdpSendBlock* block)
    {
        if (block == nullptr)
            return;
        if (gUdpSendBlockFreeList.size() < UDP_SEND_BLOCK_POOL_MAX) {
            gUdpSendBlockFreeList.push_back(block);
            return;
        }
        delete block;
    }

    static void free_udp_send_block_pool()
    {
        for (size_t i = 0; i < gUdpSendBlockFreeList.size(); i++) {
            delete gUdpSendBlockFreeList[i];
        }
        gUdpSendBlockFreeList.clear();
    }

    static void on_udp_send_block_done(uv_udp_send_t* req, int status)
    {
        if (status < 0) {
            std::fprintf(stderr, "[UDP] send failed: %s\n", uv_strerror(status));
        }
        UdpSendBlock* block = reinterpret_cast<UdpSendBlock*>(
            reinterpret_cast<char*>(req) - offsetof(UdpSendBlock, req));
        release_udp_send_block(block);
    }

    //把对端地址格式化成 "ip:port" 便于日志排查
    static void peer_to_string(const PeerAddr& peer, char* out, size_t outLen)
    {
        char ip[INET6_ADDRSTRLEN] = { 0 };
        int port = 0;
        if (peer.family == AF_INET) {
            uv_ip4_name(const_cast<sockaddr_in*>(&peer.addr.v4), ip, sizeof(ip));
            port = ntohs(peer.addr.v4.sin_port);
        }
        else {
            uv_ip6_name(const_cast<sockaddr_in6*>(&peer.addr.v6), ip, sizeof(ip));
            port = ntohs(peer.addr.v6.sin6_port);
        }
        snprintf(out, outLen, "%s:%d", ip, port);
    }

    //提交一个已组装好的udp发送块，所有权交给libuv，完成后在回调里回收
    static void send_udp_block(uv_udp_t* socket, const PeerAddr& dstAddr, UdpSendBlock* block, int packetLen)
    {
        if (socket == nullptr || block == nullptr || packetLen <= 0 || packetLen > MAX_PACKET_SIZE) {
            release_udp_send_block(block);
            return;
        }

        uv_buf_t buf = uv_buf_init(block->data, (unsigned int)packetLen);
        const sockaddr* target = (dstAddr.family == AF_INET)
            ? reinterpret_cast<const sockaddr*>(&dstAddr.addr.v4)
            : reinterpret_cast<const sockaddr*>(&dstAddr.addr.v6);

        int r = uv_udp_send(&block->req, socket, &buf, 1, target, on_udp_send_block_done);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] send to client failed: %s\n", uv_strerror(r));
            release_udp_send_block(block);
        }
    }



    void on_alloc_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
        /*buf->base = static_cast<char*>(std::malloc(suggested_size));
        buf->len = static_cast<decltype(buf->len)>(suggested_size);*/

       //udp 的 suggested_size 是64K，按它分配会瞬间吃光内存池，这里限制到单个最大包长
       unsigned int size = (unsigned int)(suggested_size > MAX_PACKET_SIZE ? MAX_PACKET_SIZE : suggested_size);
       char* memPtr = ((NetPackageMemPoolManager*)handle->data)->allocPtr(size);
       buf->base = memPtr;
       buf->len = size;
    }

    // 每轮进入IO 等待前执行
    void on_prepare_cb(uv_prepare_t* handle) {
        ServerNetAppManager::getInstance()->_on_prepare_cb(handle);
    }

    // 每轮 IO 处理后执行
    void on_check_cb(uv_check_t* handle) {
        ServerNetAppManager::getInstance()->_on_check_cb(handle);
    }


    void on_new_tcp_connection(uv_stream_t* server, int status) {
        ServerNetAppManager::getInstance()->_on_new_tcp_connection(server, status);
    }
   

    void on_tcp_client_closed(uv_handle_t* handle) {
        ServerNetAppManager::getInstance()->_on_tcp_client_closed(handle);
    }


    void on_tcp_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
        ServerNetAppManager::getInstance()->_on_tcp_read(stream, nread, buf);
    }

    // 在网络线程执行主线程发过来的命令
    void on_async_cmd(uv_async_t* h) {
        ServerNetAppManager::getInstance()->_on_async_cmd(h);
    }

    void on_tcp_send_done(uv_write_t* req, int status)
    {
        MainThreadCommand* cmd = static_cast<MainThreadCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_tcp_send_done() failed: %s\n", uv_strerror(status));
        }
        delete cmd;
        delete req;
    }

    void on_tcp_send_cmd_done(uv_write_t* req, int status)
    {
        MainThreadCommand* cmd = static_cast<MainThreadCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_tcp_send_cmd_done() failed: %s\n", uv_strerror(status));
        }
        delete cmd;
        delete req;
    }


    void on_udp_send_done(uv_udp_send_t* req, int status)
    {
        MainThreadCommand* cmd = static_cast<MainThreadCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_udp_send_done() failed: %s\n", uv_strerror(status));
        }
        delete cmd;
        delete req;
    }

    void on_udp_send_cmd_done(uv_udp_send_t* req, int status)
    {
        MainThreadCommand* cmd = static_cast<MainThreadCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_udp_send_cmd_done() failed: %s\n", uv_strerror(status));
        }
        delete cmd;
        delete req;
    }


    //udp接受到数据回调addr表示对端地址
    void on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* addr, unsigned flags)
    {
        ServerNetAppManager::getInstance()->_on_udp_recv_cb(handle, nread, buf, addr, flags);
    }

    //kcp收发与超时清理定时器
    void on_tick_timer(uv_timer_t* handle)
    {
        ServerNetAppManager::getInstance()->_on_tick_timer(handle);
    }
   

	ServerNetAppManager::ServerNetAppManager()
	{
        serverStartTime  = std::chrono::steady_clock::now();
        mNetThreadMemPoolMgr = nullptr;
        mMainThreadMemPoolMgr = nullptr;

        //用系统CSPRNG播种本地随机流，后续随机数从本地PRNG流生成，兼顾安全和速度
        std::uint64_t seed = 0;
        if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&seed), sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            //CSPRNG失败时兜底
            std::random_device rd;
            seed = ((std::uint64_t)rd() << 32) ^ (std::uint64_t)rd();
            seed ^= (std::uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count();
        }
        mRandomEngine.seed(seed);

        //conv自增起点取随机值，保证进程内唯一且初始不可预测
        std::uint32_t convStart = (std::uint32_t)(mRandomEngine() & 0xFFFFFFFFu);
        if (convStart == 0)
            convStart = 1;
        mNextConv.store(convStart, std::memory_order_relaxed);
	}

	ServerNetAppManager::~ServerNetAppManager()
	{
	
	}



	ServerNetAppManager* ServerNetAppManager::getInstance()
	{
		if (mInstance == NULL)
		{
			mInstance = new ServerNetAppManager();
		}
		return mInstance;
	}

    void ServerNetAppManager::net_thread_loop(ServerNetAppManager* netMgr)
    {
        uv_loop_t* loop = uv_default_loop();
        m_loop = loop;

        mNetThreadMemPoolMgr = new NetPackageMemPoolManager();

        //kcp 内部segment分配走定长内存池，大块分配回退malloc，必须在任何 ikcp_create 之前安装
        ikcp_allocator(kcp_pool_alloc, kcp_pool_free);

        // TCP 服务器
        uv_tcp_init(loop, &m_tcp_socket);
     
        sockaddr_in tcp_addr{};
        uv_ip4_addr("0.0.0.0", mTcpPort, &tcp_addr);
        int r = uv_tcp_bind(&m_tcp_socket, reinterpret_cast<const sockaddr*>(&tcp_addr), 0);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] bind 0.0.0.0:%d failed: %s\n", mTcpPort, uv_strerror(r));
            _notify_net_thread_init(false);
            return ;
        }
        r = uv_listen(reinterpret_cast<uv_stream_t*>(&m_tcp_socket), 128, on_new_tcp_connection);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] listen failed: %s\n", uv_strerror(r));
            _notify_net_thread_init(false);
            return ;
        }
        m_tcp_socket.data = mNetThreadMemPoolMgr;
        std::printf("[TCP] listening on 0.0.0.0:%d\n", mTcpPort);

        // UDP 服务器
        uv_udp_init(loop, &m_udp_socket);

        sockaddr_in udp_addr{};
        uv_ip4_addr("0.0.0.0", mUdpPort, &udp_addr);
        r = uv_udp_bind(&m_udp_socket, reinterpret_cast<const sockaddr*>(&udp_addr), 0);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] bind 0.0.0.0:%d failed: %s\n", mUdpPort, uv_strerror(r));
            _notify_net_thread_init(false);
            return;
        }
        m_udp_socket.data = mNetThreadMemPoolMgr;

        r = uv_udp_recv_start(&m_udp_socket, on_alloc_buffer, on_udp_recv_cb);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] recv_start failed: %s\n", uv_strerror(r));
            _notify_net_thread_init(false);
            return;
        }
        std::printf("[UDP] listening on 0.0.0.0:%d\n", mUdpPort);

        uv_async_init(loop, &m_async, on_async_cmd);

        //kcp 更新、超时清理、内存池回收都靠这个定时器驱动
        uv_timer_init(loop, &m_tick_timer);
        uv_timer_start(&m_tick_timer, on_tick_timer, NET_TICK_INTERVAL_MS, NET_TICK_INTERVAL_MS);

 
        uv_prepare_init(loop, &m_prepare_t); //uv每次进入IO等待期执行回调
        uv_prepare_start(&m_prepare_t, on_prepare_cb);
         
        uv_check_init(loop, &m_check_t);  //uv每次IO完成后执行回调
        uv_check_start(&m_check_t, on_check_cb);

        //所有handle和uv_async都已初始化，通知start()返回
        _notify_net_thread_init(true);



        
        //会阻塞进入网络事件循环，不占用cpu，内核事件驱动
        uv_run(loop, UV_RUN_DEFAULT);    //UV_RUN_ONCE  UV_RUN_NOWAIT

        int res = uv_loop_close(loop);
        if (res == UV_EBUSY) //没有关闭成功还有未释放的handle
        {
            fprintf(stderr, "[net] uv_loop_close failed: %s\n", uv_strerror(res));
            uv_print_all_handles(loop, stderr);   // Debug 下定位漏关的 handle
        }


        m_loop = nullptr;
    }



	void ServerNetAppManager::update(float dtime)
	{
		
		
	}

	bool ServerNetAppManager::start(int tcpPort, int udpPort)
	{
        mainThreadId = std::this_thread::get_id();
        mTcpPort = tcpPort;
        mUdpPort = udpPort;

        //主线程发送内存池，必须在主线程创建（allocPtr/freePtr要求调用线程是池所属线程）
        if (mMainThreadMemPoolMgr == nullptr)
            mMainThreadMemPoolMgr = new NetPackageMemPoolManager();

        if (!mNetThread)
        {
            {
                std::lock_guard<std::mutex> lk(mInitMutex);
                mNetThreadInited = false;
                mNetThreadInitOk = false;
            }
            mNetThread = new std::thread(std::bind(&ServerNetAppManager::net_thread_loop, this, std::placeholders::_1), this);

            //只在这里等待一次网络线程初始化完成，之后主线程可直接投递命令和uv_async_send
            std::unique_lock<std::mutex> lk(mInitMutex);
            mInitCv.wait(lk, [this] { return mNetThreadInited; });
            return mNetThreadInitOk;
        }

        return true;
	}


    void ServerNetAppManager::_notify_net_thread_init(bool ok)
    {
        {
            std::lock_guard<std::mutex> lk(mInitMutex);
            mNetThreadInitOk = ok;
            mNetThreadInited = true;
        }
        mInitCv.notify_one();
    }

    void ServerNetAppManager::stop()
    {
        //只能在主线程调用
        assert(mainThreadId == std::this_thread::get_id() && "error: stop(), only can call in main thread!");

        if (mNetThread == nullptr)
            return;

        MainThreadCommand* cmd = new MainThreadCommand();
        cmd->cmdId = MainCommandID::CMD_STOP;
        _post_command(cmd);
    }


    void ServerNetAppManager::_post_command(MainThreadCommand* cmd)
    {
        if (cmd == nullptr)
            return;
        {
            std::lock_guard<std::mutex> lk(mCommadMutex);
            mCommandVec.push_back(cmd);
        }
        uv_async_send(&m_async);
    }




    
    //处理发送主线程的消息
    void ServerNetAppManager::_on_prepare_cb(uv_prepare_t* handle)
    {


    }

    void ServerNetAppManager::_on_check_cb(uv_check_t* handle)
    {
    }

    void ServerNetAppManager::_on_new_tcp_connection(uv_stream_t* server, int status)
    {
        if (status < 0) {
            std::fprintf(stderr, "[TCP] accept failed: %s\n", uv_strerror(status));
            return;
        }

        TcpClient* client = new TcpClient();
        uv_tcp_init(m_loop, &client->handle);
        client->handle.data = client;

        if (uv_accept(server, reinterpret_cast<uv_stream_t*>(&client->handle)) != 0) {
            uv_close(reinterpret_cast<uv_handle_t*>(&client->handle), on_tcp_client_closed);
            return;
        }

        sockaddr_storage peer{};
        int peer_len = static_cast<int>(sizeof(peer));
        if (uv_tcp_getpeername(&client->handle, reinterpret_cast<sockaddr*>(&peer), &peer_len) == 0) {
            char ip[64] = { 0 };
            int port = 0;
            if (peer.ss_family == AF_INET) {
                sockaddr_in* addr4 = reinterpret_cast<sockaddr_in*>(&peer);
                uv_ip4_name(addr4, ip, sizeof(ip));
                port = ntohs(addr4->sin_port);
            }
            else if (peer.ss_family == AF_INET6) {
                sockaddr_in6* addr6 = reinterpret_cast<sockaddr_in6*>(&peer);
                uv_ip6_name(addr6, ip, sizeof(ip));
                port = ntohs(addr6->sin6_port);
            }
            std::printf("[TCP] client connected: %s:%d\n", ip, port);
        }

        int r = uv_read_start(reinterpret_cast<uv_stream_t*>(&client->handle), on_alloc_buffer, on_tcp_read);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] uv_read_start failed: %s\n", uv_strerror(r));
            uv_close(reinterpret_cast<uv_handle_t*>(&client->handle), on_tcp_client_closed);
        }
    }


    void ServerNetAppManager::_on_tcp_client_closed(uv_handle_t * handle)
    {
        TcpClient* client = static_cast<TcpClient*>(handle->data);
        std::printf("[TCP] client disconnected\n");
        delete client;
    }


    void ServerNetAppManager::_on_tcp_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf)
    {
        
        if (nread > 0) {
            std::string payload(buf->base, static_cast<size_t>(nread));
            std::printf("[client] recv: %s\n", payload.c_str());
        }
        else if (nread < 0) {
            //客户端句柄已经不可读，需要关闭句柄，可能是优雅退出也可能是强制中断
            if (nread != UV_EOF) {
                std::fprintf(stderr, "[client] read failed: %s\n", uv_strerror(static_cast<int>(nread)));
            }
            std::printf("[client] connection closed\n");
        
            // 关闭客户端句柄
            uv_close((uv_handle_t*)stream, on_tcp_client_closed);

            mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }
        //不再释放从内存池中复用
        //std::free(buf->base);
        if (nread == 0) {
            mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }

        //tcp 通道暂时只做回显，内存直接归还
          mNetThreadMemPoolMgr->freePtr(buf->base);
    }

    void ServerNetAppManager::_on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* addr, unsigned flags)
    {
        if (nread < 0) {
            if (nread != UV_EOF)
                fprintf(stderr, "recv error: %s\n", uv_strerror((int)nread));
            if (buf->base)
                mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }
        if (nread == 0 || addr == nullptr || buf->base == nullptr) {
            //nread为0是收包结束通知，addr为空，直接归还
            if (buf->base)
                mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }
      
        if (flags & UV_UDP_PARTIAL) {
            fprintf(stderr, "truncated udp packet, drop\n");
            if (!(flags & UV_UDP_MMSG_CHUNK))
                mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }

        if (flags & UV_UDP_MMSG_CHUNK) {
            //批量收包的单条报文，整块buffer要等 MMSG_FREE 才能释放，这里必须拷贝一份
            char* data = mNetThreadMemPoolMgr->allocPtr((unsigned int)nread);
            memcpy(data, buf->base, (size_t)nread);
            _process_udp_datagram(data, nread, addr);
            return;
        }

        if (flags & UV_UDP_MMSG_FREE) {
            //recvmmsg 收尾，释放整块 buffer
            mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }
      
        //普通单包，内存所有权交给 _process_udp_datagram
        _process_udp_datagram(buf->base, nread, addr);
    }


    void ServerNetAppManager::_process_udp_datagram(char* data, ssize_t nread, const sockaddr* addr)
    {
        PeerAddr peer{};
        if (addr->sa_family == AF_INET) {
            peer.family = AF_INET;
            memcpy(&peer.addr.v4, addr, sizeof(sockaddr_in));
        }
        else if (addr->sa_family == AF_INET6) {
            peer.family = AF_INET6;
            memcpy(&peer.addr.v6, addr, sizeof(sockaddr_in6));
        }
        else {
            mNetThreadMemPoolMgr->freePtr(data);
            return;
        }

        const unsigned char channel = (unsigned char)data[0];

        //握手包走独立信道，和已连接的数据包完全隔离，避免连上之后误喂给kcp
        if (channel == HANDSHAKE_CHANNEL) {
            _handle_udp_handshake(data, nread, peer);
            mNetThreadMemPoolMgr->freePtr(data);
            return;
        }

        std::uint32_t* slotPtr = _find_connected_slot(peer);
        if (slotPtr == nullptr) {
            //未知地址，不是握手也不是已连接用户，丢弃
            mNetThreadMemPoolMgr->freePtr(data);
            return;
        }

        std::uint32_t slotIndex = *slotPtr;
        UdpClientSlot& slot = mClientSlots[slotIndex];
        UdpClient& client = slot.client;
        client.timeoutTime = _now_ms() + CONNECTED_IDLE_TIMEOUT_MS;
        UdpClientHandle clientHandle = ((UdpClientHandle)slot.generation << 32) | slotIndex;

        if (channel == RELIABLE_CHANNEL) {
            if (nread > KCP_OUT_HEADER_SIZE) {
                //ikcp_input 会把数据拷贝进自己的分段队列，这里可以直接归还
                ikcp_input(client.kcp, data + KCP_OUT_HEADER_SIZE, (long)(nread - KCP_OUT_HEADER_SIZE));
            }
            mNetThreadMemPoolMgr->freePtr(data);
            _drain_kcp_recv(client, peer, clientHandle);
        }
        else if (channel == UN_RELIABLE_CHANNEL) {
            if (nread > KCP_OUT_HEADER_SIZE) {
                //不可靠信道直接投递给主线程，内存所有权移交
                _push_receive_package(data, (unsigned int)nread, data + KCP_OUT_HEADER_SIZE
                    , (unsigned int)(nread - KCP_OUT_HEADER_SIZE), peer, clientHandle);
            }
            else {
                mNetThreadMemPoolMgr->freePtr(data);
            }
        }
        else {
            printf("error udp recv channel :%d\n", channel);
            mNetThreadMemPoolMgr->freePtr(data);
        }
    }


    bool ServerNetAppManager::_make_ipv4_key(const PeerAddr& peer, std::uint64_t& key)
    {
        if (peer.family != AF_INET)
            return false;
        key = ((std::uint64_t)(std::uint32_t)peer.addr.v4.sin_addr.s_addr << 16)
            | (std::uint16_t)peer.addr.v4.sin_port;
        return true;
    }


    std::uint32_t ServerNetAppManager::_alloc_client_slot()
    {
        std::uint32_t slotIndex;
        if (!mFreeClientSlots.empty()) {
            slotIndex = mFreeClientSlots.back();
            mFreeClientSlots.pop_back();
        }
        else {
            slotIndex = (std::uint32_t)mClientSlots.size();
            mClientSlots.emplace_back();
        }

        UdpClientSlot& slot = mClientSlots[slotIndex];
        slot.client = UdpClient();
        slot.inUse = true;
        slot.generation++;
        if (slot.generation == 0)
            slot.generation = 1;  //跳过0，句柄0保留为无效值
        return slotIndex;
    }


    void ServerNetAppManager::_free_client_slot(std::uint32_t slotIndex)
    {
        if (slotIndex >= mClientSlots.size())
            return;
        UdpClientSlot& slot = mClientSlots[slotIndex];
        if (!slot.inUse)
            return;
        slot.inUse = false;
        mFreeClientSlots.push_back(slotIndex);
    }


    UdpClient* ServerNetAppManager::_get_slot_client(std::uint32_t slotIndex)
    {
        if (slotIndex >= mClientSlots.size() || !mClientSlots[slotIndex].inUse)
            return nullptr;
        return &mClientSlots[slotIndex].client;
    }


    UdpClient* ServerNetAppManager::_get_client_by_handle(UdpClientHandle handle)
    {
        if (handle == 0)
            return nullptr;
        std::uint32_t slotIndex = (std::uint32_t)(handle & 0xFFFFFFFFULL);
        std::uint32_t generation = (std::uint32_t)(handle >> 32);
        if (slotIndex >= mClientSlots.size())
            return nullptr;
        UdpClientSlot& slot = mClientSlots[slotIndex];
        if (!slot.inUse || slot.generation != generation)
            return nullptr;
        return &slot.client;
    }


    std::uint32_t* ServerNetAppManager::_find_pending_slot(const PeerAddr& peer)
    {
        std::uint64_t key;
        if (_make_ipv4_key(peer, key)) {
            auto itr = mPendingAddrV4.find(key);
            return itr == mPendingAddrV4.end() ? nullptr : &itr->second;
        }
        auto itr = mPendingAddrV6.find(peer);
        return itr == mPendingAddrV6.end() ? nullptr : &itr->second;
    }


    std::uint32_t* ServerNetAppManager::_find_connected_slot(const PeerAddr& peer)
    {
        std::uint64_t key;
        if (_make_ipv4_key(peer, key)) {
            auto itr = mConnectedAddrV4.find(key);
            return itr == mConnectedAddrV4.end() ? nullptr : &itr->second;
        }
        auto itr = mConnectedAddrV6.find(peer);
        return itr == mConnectedAddrV6.end() ? nullptr : &itr->second;
    }


    void ServerNetAppManager::_add_pending_slot(const PeerAddr& peer, std::uint32_t slotIndex)
    {
        std::uint64_t key;
        if (_make_ipv4_key(peer, key))
            mPendingAddrV4[key] = slotIndex;
        else
            mPendingAddrV6[peer] = slotIndex;
    }


    void ServerNetAppManager::_erase_pending_slot(const PeerAddr& peer)
    {
        std::uint64_t key;
        if (_make_ipv4_key(peer, key))
            mPendingAddrV4.erase(key);
        else
            mPendingAddrV6.erase(peer);
    }


    void ServerNetAppManager::_add_connected_slot(const PeerAddr& peer, std::uint32_t slotIndex)
    {
        std::uint64_t key;
        if (_make_ipv4_key(peer, key))
            mConnectedAddrV4[key] = slotIndex;
        else
            mConnectedAddrV6[peer] = slotIndex;
    }


    void ServerNetAppManager::_erase_connected_slot(const PeerAddr& peer)
    {
        std::uint64_t key;
        if (_make_ipv4_key(peer, key))
            mConnectedAddrV4.erase(key);
        else
            mConnectedAddrV6.erase(peer);
    }


    void ServerNetAppManager::_handle_udp_handshake(const char* data, ssize_t nread, const PeerAddr& peer)
    {
        if (nread < (ssize_t)HANDSHAKE_PACKET_SIZE) {
            fprintf(stderr, "[UDP] handshake packet too short: %zd\n", nread);
            return;
        }

        const UdpHandshake* hs = reinterpret_cast<const UdpHandshake*>(data + KCP_OUT_HEADER_SIZE);
        const MessageId msgId = (MessageId)hs->msgId;

        if (msgId == MessageId::MSG_C2S_UdpConnect) {
            //已经正式连接过，直接回成功并把conv下发，客户端掉线重连/服务端未重启时可自愈
            if (std::uint32_t* connectedSlot = _find_connected_slot(peer)) {
                UdpClient& connected = mClientSlots[*connectedSlot].client;
                connected.timeoutTime = _now_ms() + CONNECTED_IDLE_TIMEOUT_MS;
                _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnectSuccess, hs->seq
                    , connected.conv, UdpConnectResult::OK, connected.session);
                return;
            }

            //同一地址重复请求（客户端重试、丢包），幂等返回同一个session，只刷新有效期
            if (std::uint32_t* pendingSlot = _find_pending_slot(peer)) {
                UdpClient& pending = mClientSlots[*pendingSlot].client;
                pending.timeoutTime = _now_ms() + PENDING_CONNECT_TIMEOUT_MS;
                _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnect, hs->seq
                    , pending.conv, UdpConnectResult::OK, pending.session);
                return;
            }

            if (mPendingAddrV4.size() + mPendingAddrV6.size() >= MAX_PENDING_CONNECT_CLIENT) {
                _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnect, hs->seq
                    , 0, UdpConnectResult::SERVER_BUSY, "");
                return;
            }

            std::uint32_t slotIndex = _alloc_client_slot();
            UdpClient& newClient = mClientSlots[slotIndex].client;
            newClient.clientAddr = peer;
            newClient.clinetState = (int)UdpClientState::PENDING;
            //session生成后查重，避免覆盖mSessionToAddr里已有记录
            do {
                std::string generated = _generate_session();
                memcpy(newClient.session, generated.data(), SESSION_STRING_LEN);
                newClient.session[SESSION_STRING_LEN] = '\0';
            } while (mSessionToAddr.find(std::string(newClient.session)) != mSessionToAddr.end());
            newClient.conv = _generate_conv();
            newClient.timeoutTime = _now_ms() + PENDING_CONNECT_TIMEOUT_MS;

            //kcp user直接指向稳定的槽位内客户端对象，不再额外堆分配UdpKcpContext
            newClient.kcp = ikcp_create(newClient.conv, &newClient);
            newClient.kcp->output = &ServerNetAppManager::_kcp_output_cb;
            //flush直接从发送块池申请输出缓冲，输出回调不再分配和拷贝
            newClient.kcp->output_alloc = &ServerNetAppManager::_kcp_output_buffer_alloc;
            ikcp_nodelay(newClient.kcp, 1, 10, 2, 1);
            ikcp_wndsize(newClient.kcp, 128, 128);
            ikcp_setmtu(newClient.kcp, KCP_UDP_MTU);

            mSessionToAddr[std::string(newClient.session)] = peer;
            _add_pending_slot(peer, slotIndex);

            char addrText[64] = { 0 };
            peer_to_string(peer, addrText, sizeof(addrText));
            printf("[UDP] pending connect from %s, session=%s conv=%u\n"
                , addrText, newClient.session, newClient.conv);

            _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnect, hs->seq
                , newClient.conv, UdpConnectResult::OK, newClient.session);
            return;
        }

        if (msgId == MessageId::MSG_C2S_UdpConnectVerify) {
            std::string session(hs->session, SESSION_STRING_LEN);

            auto sessionItr = mSessionToAddr.find(session);
            if (sessionItr == mSessionToAddr.end()) {
                _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnectSuccess, hs->seq
                    , 0, UdpConnectResult::SESSION_INVALID, "");
                return;
            }

            std::uint32_t* pendingSlot = _find_pending_slot(sessionItr->second);
            if (pendingSlot == nullptr) {
                mSessionToAddr.erase(sessionItr);
                _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnectSuccess, hs->seq
                    , 0, UdpConnectResult::SESSION_INVALID, "");
                return;
            }

            std::uint32_t slotIndex = *pendingSlot;
            UdpClient& pending = mClientSlots[slotIndex].client;
            //严格校验 IP+端口，防止别人抢注session
            if (!PeerAddrEqual()(pending.clientAddr, peer)) {
                printf("[UDP] session %s addr mismatch, drop\n", session.c_str());
                _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnectSuccess, hs->seq
                    , 0, UdpConnectResult::ADDR_MISMATCH, "");
                return;
            }

            //正式接入：槽位原地改状态，kcp/user指针/窗口全部保留，不搬移不重建
            PeerAddr pendingAddr = sessionItr->second;
            pending.clinetState = (int)UdpClientState::CONNECTED;
            pending.timeoutTime = _now_ms() + CONNECTED_IDLE_TIMEOUT_MS;

            mSessionToAddr.erase(sessionItr);
            _erase_pending_slot(pendingAddr);
            _add_connected_slot(peer, slotIndex);

            size_t online = 0;
            for (size_t i = 0; i < mClientSlots.size(); i++) {
                if (mClientSlots[i].inUse && mClientSlots[i].client.clinetState == (int)UdpClientState::CONNECTED)
                    online++;
            }

            char addrText[64] = { 0 };
            peer_to_string(peer, addrText, sizeof(addrText));
            printf("[UDP] client connected %s, session=%s conv=%u, online=%zu\n"
                , addrText, pending.session, pending.conv, online);

            _send_handshake_reply(peer, (std::uint16_t)MessageId::MSG_S2C_UdpConnectSuccess, hs->seq
                , pending.conv, UdpConnectResult::OK, pending.session);
            return;
        }

        //未知握手消息，忽略
    }


    void ServerNetAppManager::_send_handshake_reply(const PeerAddr& peer, std::uint16_t msgId, std::uint32_t seq
        , std::uint32_t conv, UdpConnectResult result, const char* session)
    {
        UdpSendBlock* block = alloc_udp_send_block();
        block->data[0] = (char)HANDSHAKE_CHANNEL;

        UdpHandshake* hs = reinterpret_cast<UdpHandshake*>(block->data + KCP_OUT_HEADER_SIZE);
        *hs = UdpHandshake{};
        hs->msgId = msgId;
        hs->seq = seq;
        hs->conv = conv;
        hs->result = (std::uint8_t)result;
        if (session != nullptr && session[0] != '\0') {
            size_t sessionLen = strlen(session);
            if (sessionLen > SESSION_STRING_LEN)
                sessionLen = SESSION_STRING_LEN;
            memcpy(hs->session, session, sessionLen);
        }

        send_udp_block(&m_udp_socket, peer, block, (int)HANDSHAKE_PACKET_SIZE);
    }


    void ServerNetAppManager::_send_udp_raw(const PeerAddr& dstAddr, const void* data, int len)
    {
        if (len <= 0 || data == nullptr || len > MAX_PACKET_SIZE)
            return;

        UdpSendBlock* block = alloc_udp_send_block();
        memcpy(block->data, data, (size_t)len);
        send_udp_block(&m_udp_socket, dstAddr, block, len);
    }


    char* ServerNetAppManager::alloc_reliable_send_buffer(const PeerAddr& dstAddr, unsigned int len)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: alloc_reliable_send_buffer(), only can call in main thread!");

        if (len == 0 || len + PTR_HEAD_SIZE + 8 > (unsigned int)(MemPoolSize - sizeof(MemDataObjPool)) || mMainThreadMemPoolMgr == nullptr)
            return nullptr;

        //主线程池直接申请业务体缓冲，调用方写入后帧尾统一提交，省掉调用方数据到池缓冲的拷贝
        char* pBuf = mMainThreadMemPoolMgr->allocPtr((int)len);

        mToSendPackageQueue.emplace_back(pBuf, (int)len, true);
        WriteRequest& wr = mToSendPackageQueue.back();
        wr.kind = WriteRequest::Kind::UDP_RELIABLE;
        wr.peerAddr = dstAddr;
        wr.clientHandle = 0;
        return pBuf;
    }


    char* ServerNetAppManager::alloc_reliable_send_buffer(UdpClientHandle clientHandle, unsigned int len)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: alloc_reliable_send_buffer(handle), only can call in main thread!");

        if (clientHandle == 0 || len == 0 || len + PTR_HEAD_SIZE + 8 > (unsigned int)(MemPoolSize - sizeof(MemDataObjPool)) || mMainThreadMemPoolMgr == nullptr)
            return nullptr;

        char* pBuf = mMainThreadMemPoolMgr->allocPtr((int)len);

        mToSendPackageQueue.emplace_back(pBuf, (int)len, true);
        WriteRequest& wr = mToSendPackageQueue.back();
        wr.kind = WriteRequest::Kind::UDP_RELIABLE;
        wr.clientHandle = clientHandle;
        return pBuf;
    }


    char* ServerNetAppManager::alloc_unreliable_send_buffer(const PeerAddr& dstAddr, unsigned int len)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: alloc_unreliable_send_buffer(), only can call in main thread!");

        if (len == 0 || len + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE || mMainThreadMemPoolMgr == nullptr)
            return nullptr;

        //预留1字节信道头，网络线程拿到池内存后直接uv_udp_send，无额外拷贝
        char* pBuf = mMainThreadMemPoolMgr->allocPtr((int)(len + KCP_OUT_HEADER_SIZE));
        pBuf[0] = (char)UN_RELIABLE_CHANNEL;

        mToSendPackageQueue.emplace_back(pBuf, (int)(len + KCP_OUT_HEADER_SIZE), true);
        WriteRequest& wr = mToSendPackageQueue.back();
        wr.kind = WriteRequest::Kind::UDP_UNRELIABLE;
        wr.peerAddr = dstAddr;
        wr.clientHandle = 0;
        return pBuf + KCP_OUT_HEADER_SIZE;
    }


    char* ServerNetAppManager::alloc_unreliable_send_buffer(UdpClientHandle clientHandle, unsigned int len)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: alloc_unreliable_send_buffer(handle), only can call in main thread!");

        if (clientHandle == 0 || len == 0 || len + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE || mMainThreadMemPoolMgr == nullptr)
            return nullptr;

        char* pBuf = mMainThreadMemPoolMgr->allocPtr((int)(len + KCP_OUT_HEADER_SIZE));
        pBuf[0] = (char)UN_RELIABLE_CHANNEL;

        mToSendPackageQueue.emplace_back(pBuf, (int)(len + KCP_OUT_HEADER_SIZE), true);
        WriteRequest& wr = mToSendPackageQueue.back();
        wr.kind = WriteRequest::Kind::UDP_UNRELIABLE;
        wr.clientHandle = clientHandle;
        return pBuf + KCP_OUT_HEADER_SIZE;
    }


    void ServerNetAppManager::send_unreliable(PeerAddr& dstAddr, const void* data, int len)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: send_unreliable(), only can call in main thread!");

        if (data == nullptr || len <= 0)
            return;

        char* dst = alloc_unreliable_send_buffer(dstAddr, (unsigned int)len);
        if (dst != nullptr)
            memcpy(dst, data, (size_t)len);
    }


    void ServerNetAppManager::_return_main_send_buffer(char* ptr)
    {
        if (ptr == nullptr)
            return;

        std::lock_guard<std::mutex> lk(mReturnedMainSendBufferMutex);
        mReturnedMainSendBuffers.push_back(ptr);
    }


    void ServerNetAppManager::_on_udp_send_req_done(uv_udp_send_t* req, int status)
    {
        if (status < 0) {
            std::fprintf(stderr, "[UDP] send failed: %s\n", uv_strerror(status));
        }

        ServerNetAppManager* mgr = getInstance();
        if (req != nullptr) {
            WriteRequest* wr = reinterpret_cast<WriteRequest*>(
                reinterpret_cast<char*>(req) - offsetof(WriteRequest, udpReq));
            if (wr->pBuf != nullptr) {
                mgr->_return_main_send_buffer(wr->pBuf);
                wr->pBuf = nullptr;
            }
        }

        if (mgr->mNetPendingUdpSends > 0)
            --mgr->mNetPendingUdpSends;
        //在途请求全部完成后清理本批请求，并继续处理期间新提交的下一批
        if (mgr->mNetPendingUdpSends == 0 && !mgr->mNetDrainingSendQueue) {
            mgr->mNetInFlightRequests.clear();
            mgr->_drain_send_queue();
        }
    }


    void ServerNetAppManager::_drain_send_queue()
    {
        //上一批还有在途udp发送或正在发送中，等完成回调再继续，保持mNetInFlightRequests地址稳定
        if (mNetDrainingSendQueue || mNetPendingUdpSends > 0)
            return;

        {
            std::lock_guard<std::mutex> lk(mSendQueueMutex);
            if (mSendingPackageQueue.empty())
                return;
            //整批直接交换内存，无逐包拷贝
            mNetInFlightRequests.clear();
            mNetInFlightRequests.swap(mSendingPackageQueue);
        }

        mNetDrainingSendQueue = true;
        mPendingFlushClients.clear();
        for (size_t i = 0; i < mNetInFlightRequests.size(); i++) {
            WriteRequest& wr = mNetInFlightRequests[i];
            if (wr.pBuf == nullptr || wr.bufLen <= 0)
                continue;

            if (wr.kind == WriteRequest::Kind::UDP_RELIABLE) {
                UdpClient* client = nullptr;
                if (wr.clientHandle != 0) {
                    //按句柄直接定位槽位，无需地址哈希查表
                    client = _get_client_by_handle(wr.clientHandle);
                    if (client != nullptr && client->clinetState != (int)UdpClientState::CONNECTED)
                        client = nullptr;
                }
                else {
                    if (std::uint32_t* slotPtr = _find_connected_slot(wr.peerAddr))
                        client = &mClientSlots[*slotPtr].client;
                }

                if (client == nullptr || client->kcp == nullptr) {
                    _return_main_send_buffer(wr.pBuf);
                    wr.pBuf = nullptr;
                    continue;
                }

                int r = ikcp_send(client->kcp, wr.pBuf, wr.bufLen);
                if (r < 0) {
                    std::fprintf(stderr, "[UDP] ikcp_send failed: %d len=%d\n", r, wr.bufLen);
                }
                else if (!client->needFlush) {
                    //同批发往同一客户端的消息只标记一次，批处理后统一flush一次
                    client->needFlush = true;
                    mPendingFlushClients.push_back(client);
                }

                //ikcp_send已同步拷贝进kcp分片，主线程缓冲可立即归还
                _return_main_send_buffer(wr.pBuf);
                wr.pBuf = nullptr;
            }
            else if (wr.kind == WriteRequest::Kind::UDP_UNRELIABLE) {
                PeerAddr targetAddr{};
                bool hasTarget = false;
                if (wr.clientHandle != 0) {
                    UdpClient* client = _get_client_by_handle(wr.clientHandle);
                    if (client != nullptr) {
                        targetAddr = client->clientAddr;
                        hasTarget = true;
                    }
                }
                else {
                    targetAddr = wr.peerAddr;
                    hasTarget = (targetAddr.family == AF_INET || targetAddr.family == AF_INET6);
                }

                if (!hasTarget) {
                    _return_main_send_buffer(wr.pBuf);
                    wr.pBuf = nullptr;
                    continue;
                }

                uv_buf_t buf = uv_buf_init(wr.pBuf, (unsigned int)wr.bufLen);
                const sockaddr* target = (targetAddr.family == AF_INET)
                    ? reinterpret_cast<const sockaddr*>(&targetAddr.addr.v4)
                    : reinterpret_cast<const sockaddr*>(&targetAddr.addr.v6);

                ++mNetPendingUdpSends;
                int r = uv_udp_send(&wr.udpReq, &m_udp_socket, &buf, 1, target, _on_udp_send_req_done);
                if (r != 0) {
                    std::fprintf(stderr, "[UDP] send to client failed: %s\n", uv_strerror(r));
                    --mNetPendingUdpSends;
                    _return_main_send_buffer(wr.pBuf);
                    wr.pBuf = nullptr;
                }
            }
            else {
                //TCP发送暂未接入具体tcp客户端，内存直接归还
                _return_main_send_buffer(wr.pBuf);
                wr.pBuf = nullptr;
            }
        }
        //整批可靠消息都ikcp_send完之后，每个受影响客户端只flush一次
        for (size_t i = 0; i < mPendingFlushClients.size(); i++) {
            UdpClient* client = mPendingFlushClients[i];
            client->needFlush = false;
            if (client->kcp != nullptr)
                ikcp_flush(client->kcp);
        }
        mPendingFlushClients.clear();

        mNetDrainingSendQueue = false;

        //全部是可靠包或发送失败时没有在途请求，直接清空以便下次复用
        if (mNetPendingUdpSends == 0)
            mNetInFlightRequests.clear();
    }


    void ServerNetAppManager::_push_receive_package(char* poolPtr, unsigned int bufLen, const char* dataStart
        , unsigned int dataLen, const PeerAddr& peer, UdpClientHandle clientHandle)
    {
        NetPackage package(poolPtr, bufLen, dataStart, dataLen);
        package.peerAddr = peer;
        package.bHasPeer = true;
        package.clientHandle = clientHandle;

        std::lock_guard<std::mutex> lock(mRecvQueueMutex);
        mNetReceivePackageQueue.emplace_back(package);
    }


    void ServerNetAppManager::_drain_kcp_recv(UdpClient& client, const PeerAddr& peer, UdpClientHandle clientHandle)
    {
        while (true) {
            int size = ikcp_peeksize(client.kcp);
            if (size <= 0)
                break;

            char* recvBuf = mNetThreadMemPoolMgr->allocPtr((unsigned int)size);
            int readLen = ikcp_recv(client.kcp, recvBuf, size);
            if (readLen <= 0) {
                mNetThreadMemPoolMgr->freePtr(recvBuf);
                break;
            }

            _push_receive_package(recvBuf, (unsigned int)size, recvBuf, (unsigned int)readLen, peer, clientHandle);
        }
    }


    void ServerNetAppManager::_release_udp_client(UdpClient& client)
    {
        if (client.kcp != nullptr) {
            ikcp_release(client.kcp);
            client.kcp = nullptr;
        }
    }


    void ServerNetAppManager::_sweep_timeout()
    {
        const std::int64_t now = _now_ms();

        size_t connectedCount = 0;
        for (size_t i = 0; i < mClientSlots.size(); i++) {
            UdpClientSlot& slot = mClientSlots[i];
            if (!slot.inUse)
                continue;

            UdpClient& client = slot.client;
            if (client.clinetState == (int)UdpClientState::CONNECTED)
                connectedCount++;

            if (now < client.timeoutTime)
                continue;

            if (client.clinetState == (int)UdpClientState::PENDING) {
                printf("[UDP] pending connect expired, session=%s\n", client.session);
                mSessionToAddr.erase(std::string(client.session));
                _erase_pending_slot(client.clientAddr);
                _release_udp_client(client);
                _free_client_slot((std::uint32_t)i);
            }
            else if (client.clinetState == (int)UdpClientState::CONNECTED) {
                printf("[UDP] client timeout, session=%s, online=%zu\n"
                    , client.session, connectedCount > 0 ? connectedCount - 1 : 0);
                _erase_connected_slot(client.clientAddr);
                _release_udp_client(client);
                _free_client_slot((std::uint32_t)i);
                if (connectedCount > 0)
                    connectedCount--;
            }
        }
    }


    void ServerNetAppManager::_drain_returned_buffer()
    {
        std::vector<char*> buffers;
        {
            std::lock_guard<std::mutex> lock(mReturnedBufferMutex);
            if (mReturnedBufferQueue.empty())
                return;
            buffers.swap(mReturnedBufferQueue);
        }

        for (size_t i = 0; i < buffers.size(); i++) {
            mNetThreadMemPoolMgr->freePtr(buffers[i]);
        }
    }


    void ServerNetAppManager::_on_tick_timer(uv_timer_t* handle)
    {
        const std::int64_t now = _now_ms();

        //主线程用完的内存归还到内存池
        _drain_returned_buffer();
        //内存池只前进不回退，必须定期回收空闲池，否则会无限增长
        mNetThreadMemPoolMgr->recycleIdlePools();

        //kcp 收发驱动
        for (size_t i = 0; i < mClientSlots.size(); i++) {
            UdpClientSlot& slot = mClientSlots[i];
            if (!slot.inUse || slot.client.clinetState != (int)UdpClientState::CONNECTED || slot.client.kcp == nullptr)
                continue;
            ikcp_update(slot.client.kcp, (IUINT32)now);
            ikcp_flush(slot.client.kcp);
        }

        _sweep_timeout();
    }


    std::uint32_t ServerNetAppManager::_generate_conv()
    {
        //原子自增保证进程内唯一，跳过0
        for (;;) {
            std::uint32_t conv = mNextConv.fetch_add(1, std::memory_order_relaxed) + 1;
            if (conv != 0)
                return conv;
        }
    }


    std::string ServerNetAppManager::_generate_session()
    {
        char text[SESSION_STRING_LEN + 1] = { 0 };
        for (int i = 0; i < SESSION_STRING_LEN; i += 8) {
            std::uint32_t part = (std::uint32_t)(mRandomEngine() & 0xFFFFFFFFu);
            snprintf(text + i, 9, "%08x", part);
        }
        return std::string(text, SESSION_STRING_LEN);
    }


    std::int64_t ServerNetAppManager::_now_ms()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - serverStartTime).count();
    }


    char* ServerNetAppManager::_kcp_output_buffer_alloc(int size, ikcpcb* kcp, void* user)
    {
        if (size <= 0 || size + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE)
            return nullptr;

        UdpSendBlock* block = alloc_udp_send_block();
        block->data[0] = (char)RELIABLE_CHANNEL;
        //返回给kcp写入的位置，flush组装完成后_kcp_output_cb直接把整块交出去发送
        return block->data + KCP_OUT_HEADER_SIZE;
    }


    int ServerNetAppManager::_kcp_output_cb(const char* buf, int len, ikcpcb* kcp, void* user)
    {
        if (user == nullptr || buf == nullptr || len <= 0 || len + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE)
            return -1;

        //buf来自_kcp_output_buffer_alloc返回的UdpSendBlock内部，直接还原成发送块，零拷贝发送
        UdpClient* client = reinterpret_cast<UdpClient*>(user);
        ServerNetAppManager* mgr = getInstance();
        UdpSendBlock* block = reinterpret_cast<UdpSendBlock*>(
            const_cast<char*>(buf) - KCP_OUT_HEADER_SIZE - offsetof(UdpSendBlock, data));

        send_udp_block(&mgr->m_udp_socket, client->clientAddr, block, len + KCP_OUT_HEADER_SIZE);
        return 0;
    }


    void on_write_done(uv_write_t* req, int status)
    {
        WriteRequest* wr = static_cast<WriteRequest*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] write failed: %s\n", uv_strerror(status));
        }
        delete wr;
    }

    void ServerNetAppManager::send_text(const std::string& text) 
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: send_text(), only can call in main thread!");
     
        if (text.empty() || mMainThreadMemPoolMgr == nullptr)
            return;

        char* pData = mMainThreadMemPoolMgr->allocPtr((int)text.size());
        memcpy(pData, text.data(), text.size());
        mToSendPackageQueue.emplace_back(pData, (int)text.size(), true);
        mToSendPackageQueue.back().kind = WriteRequest::Kind::TCP_TEXT;
      
    
        //uv_buf_t buf = uv_buf_init(&wr->data[0], static_cast<unsigned int>(wr->data.size()));
        //int r = uv_write(&wr->req, reinterpret_cast<uv_stream_t*>(&m_tcp_socket), &buf, 1, on_write_done);
        //if (r != 0) {
        //    std::fprintf(stderr, "[client] uv_write failed: %s\n", uv_strerror(r));
        //    delete wr;
        //}
        
    }

    void ServerNetAppManager::subMitAllSendPackageToNetThread()
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: subMitAllSendPackageToNetThread(), only can call in main thread!");

        //回收网络线程发送完成后归还的主线程内存池缓冲（freePtr要求在主线程调用）
        std::vector<char*> returned;
        {
            std::lock_guard<std::mutex> lk(mReturnedMainSendBufferMutex);
            if (!mReturnedMainSendBuffers.empty())
                returned.swap(mReturnedMainSendBuffers);
        }
        if (!returned.empty()) {
            for (size_t i = 0; i < returned.size(); i++)
                mMainThreadMemPoolMgr->freePtr(returned[i]);
            mMainThreadMemPoolMgr->recycleIdlePools();
        }

        if (mToSendPackageQueue.empty())
            return;

        bool needWake = false;
        {
            std::lock_guard<std::mutex> lock(mSendQueueMutex);
            if (mSendingPackageQueue.empty()) {
                //网络线程已取走上一批，直接交换内存，无逐包拷贝
                mSendingPackageQueue.swap(mToSendPackageQueue);
            }
            else {
                //上一批还没被网络线程取走，追加到尾部
                mSendingPackageQueue.insert(mSendingPackageQueue.end()
                    , std::make_move_iterator(mToSendPackageQueue.begin())
                    , std::make_move_iterator(mToSendPackageQueue.end()));
                mToSendPackageQueue.clear();
            }
            needWake = !mSendingPackageQueue.empty();
        }

        //整帧只唤醒网络线程一次
        if (needWake)
            uv_async_send(&m_async);
    }

    bool ServerNetAppManager::handle_net_package(NetPackage& package)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: handle_net_package(), only can call in main thread!");

        std::lock_guard<std::mutex> lock(mRecvQueueMutex);
        if (mNetReceivePackageQueue.empty())
            return false;

        package = mNetReceivePackageQueue.front();
        mNetReceivePackageQueue.pop_front();
        return true;
    }

    void ServerNetAppManager::reuse_net_package(NetPackage& package)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: reuse_net_package(), only can call in main thread!");

        //内存池属于网络线程，主线程只能把地址还回去，由网络线程统一 freePtr
        if (package.pPoolPtr == nullptr)
            return;

        {
            std::lock_guard<std::mutex> lock(mReturnedBufferMutex);
            mReturnedBufferQueue.push_back(package.pPoolPtr);
        }
        package.pPoolPtr = nullptr;
    }

    void ServerNetAppManager::_on_async_cmd(uv_async_t* h)
    {
        //处理主线程帧尾提交的发送队列
        _drain_send_queue();

        std::vector<MainThreadCommand*> commands;
        {
            std::lock_guard<std::mutex> lk(mCommadMutex);
            commands.swap(mCommandVec);
        }

        for (size_t i = 0; i < commands.size(); i++)
        {
            MainThreadCommand* cmd = commands.at(i);

            switch (cmd->cmdId)
            {
            case MainCommandID::CMD_STOP:
            {
                _close_all();
            }
                break;
            default:
                break;
            }

            delete cmd;
        }
    }

    void ServerNetAppManager::_close_all()
    {
        //tcp socket停止接收数据
        uv_read_stop(reinterpret_cast<uv_stream_t*>(&m_tcp_socket));
        //udp socket停止接收数据
        uv_udp_recv_stop(&m_udp_socket);

        uv_timer_stop(&m_tick_timer);

        //释放所有连接与待连接的kcp及槽位
        for (size_t i = 0; i < mClientSlots.size(); i++) {
            if (!mClientSlots[i].inUse)
                continue;
            _release_udp_client(mClientSlots[i].client);
            mClientSlots[i].inUse = false;
        }
        mClientSlots.clear();
        mFreeClientSlots.clear();
        mPendingAddrV4.clear();
        mPendingAddrV6.clear();
        mConnectedAddrV4.clear();
        mConnectedAddrV6.clear();
        mSessionToAddr.clear();

        //所有kcp已释放，清空segment内存池和udp发送块空闲表
        kcp_pool_clear();
        free_udp_send_block_pool();

        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_tick_timer))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_tick_timer), nullptr);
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


    //------------------------------- MainThreadCommand---------------------//
    MainThreadCommand::MainThreadCommand() : cmdId(MainCommandID::CMD_NONE)
    {

    }
    MainThreadCommand::~MainThreadCommand()
    {
        if (data != nullptr && bFreeData)
        {
            delete[] data;
        }
    }



    NetPackage::NetPackage()
    {
        msgId = MessageId::MSG_NONE;
    }

    NetPackage::NetPackage(char* poolPtr, unsigned int buflen, const char* dataStart, unsigned int readlen)
        : pPoolPtr(poolPtr)
        , bufLen(buflen)
    {
        pDataStart = dataStart;
        dataLen = (unsigned short)readlen;

        //数据体最前面2字节是消息号
        if (dataStart != nullptr && readlen >= sizeof(MessageId))
            msgId = *(const MessageId*)dataStart;
        else
            msgId = MessageId::MSG_NONE;
    }

    NetPackage::~NetPackage()
    {
        //不用释放内存，从内存池释放
    }


    
    WriteRequest::WriteRequest(char* buf, int len, bool free) : pBuf(buf)
        ,bufLen(len)
        ,bFree(free)
    {

    }

} //namespace JXNet

