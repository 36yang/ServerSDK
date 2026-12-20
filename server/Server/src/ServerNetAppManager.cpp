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









namespace JXNet
{
	ServerNetAppManager* ServerNetAppManager::mInstance = nullptr;
    std::chrono::steady_clock::time_point ServerNetAppManager::serverStartTime;
    std::int64_t ServerNetAppManager::connectTimeOutTime = 3000000; //us=3s

    int gUniqueId = 1;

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

    static void* kcp_malloc_hook(size_t size) {
        char* p = (char*)malloc(KCP_OUT_HEADER_SIZE + size); 
        if (p)
        {
            return p + KCP_OUT_HEADER_SIZE;
        }
        return nullptr;
    }

    static void kcp_free_hook(void* p) {
        if (!p) return;
        char* realPtr = (char*)p - KCP_OUT_HEADER_SIZE;
        free(realPtr);
    }



    void on_alloc_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
        /*buf->base = static_cast<char*>(std::malloc(suggested_size));
        buf->len = static_cast<decltype(buf->len)>(suggested_size);*/

       char* memPtr = ((NetPackageMemPoolManager*)handle->data)->allocPtr(suggested_size);
       buf->base = memPtr;
       buf->len = suggested_size;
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
   

	ServerNetAppManager::ServerNetAppManager()
	{
        serverStartTime  = std::chrono::steady_clock::now();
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

        // TCP 服务器：监听 0.0.0.0:3656
        uv_tcp_init(loop, &m_tcp_socket);
     
        sockaddr_in tcp_addr{};
        uv_ip4_addr("0.0.0.0", 3656, &tcp_addr);
        int r = uv_tcp_bind(&m_tcp_socket, reinterpret_cast<const sockaddr*>(&tcp_addr), 0);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] bind 0.0.0.0:3656 failed: %s\n", uv_strerror(r));
            return ;
        }
        r = uv_listen(reinterpret_cast<uv_stream_t*>(&m_tcp_socket), 128, on_new_tcp_connection);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] listen failed: %s\n", uv_strerror(r));
            return ;
        }
        m_tcp_socket.data = mNetThreadMemPoolMgr;
        std::printf("[TCP] listening on 0.0.0.0:3656\n");

        // UDP 服务器：监听 0.0.0.0:5636
        uv_udp_init(loop, &m_udp_socket);

        sockaddr_in udp_addr{};
        uv_ip4_addr("0.0.0.0", 5636, &udp_addr);
        r = uv_udp_bind(&m_udp_socket, reinterpret_cast<const sockaddr*>(&udp_addr), 0);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] bind 0.0.0.0:5636 failed: %s\n", uv_strerror(r));
            return;
        }
        m_udp_socket.data = mNetThreadMemPoolMgr;

        r = uv_udp_recv_start(&m_udp_socket, on_alloc_buffer, on_udp_recv_cb);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] recv_start failed: %s\n", uv_strerror(r));
            return;
        }
        std::printf("[UDP] listening on 0.0.0.0:5636\n");

        uv_async_init(loop, &m_async, on_async_cmd);

 
        uv_prepare_init(loop, &m_prepare_t); //uv每次进入IO等待期执行回调
        uv_prepare_start(&m_prepare_t, on_prepare_cb);
         
        uv_check_init(loop, &m_check_t);  //uv每次IO完成后执行回调
        uv_check_start(&m_check_t, on_check_cb);



        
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
        if (!mNetThread)
        {
            mNetThread = new std::thread(std::bind(&ServerNetAppManager::net_thread_loop, this, std::placeholders::_1), this);
        }
		
		return true;
	}

    void ServerNetAppManager::stop()
    {
        //只能在主线程调用
        assert(mainThreadId == mNetThread->get_id() && "error: stop(), only can call in main thread!");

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

            mNetReceivePackageQueue.emplace_back(MessageId::MSG_NONE, buf->base, buf->len, nread);
        }
        //不再释放从内存池中复用
        //std::free(buf->base);
        mNetReceivePackageQueue.emplace_back(buf->base, buf->len, nread);

    }

    void ServerNetAppManager::_on_udp_recv_cb(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* addr, unsigned flags)
    {
        if (nread < 0) {
            fprintf(stderr, "recv error: %s\n", uv_strerror(nread));
            //不再释放从内存池中复用
            //if(buf->base)
            //    free(buf->base);
            mNetThreadMemPoolMgr->freePtr(buf->base);
            //mNetReceivePackageQueue.emplace_back(MessageId::MSG_NONE, buf->base, buf->len, nread);  //通过构造一个数据包在主线程归还内存到内存池
            return;
        }
        if (nread == 0) {
            //可以直接释放，不再复用
            //if(buf->base)
            //   free(buf->base);
            mNetThreadMemPoolMgr->freePtr(buf->base);
            return;
        }
      
        if (flags & UV_UDP_PARTIAL) {
            fprintf(stderr, "truncated udp packet, drop\n");
            // 看是否是 mmsg chunk 决定要不要释放
            if (!(flags & UV_UDP_MMSG_CHUNK)) {
                //不再释放从内存池中复用
                //free(buf->base);
                mNetThreadMemPoolMgr->freePtr(buf->base);
               // mNetReceivePackageQueue.emplace_back(MessageId::MSG_NONE, buf->base, buf->len, nread);  //通过构造一个数据包在主线程归还内存到内存池
            }
            return;
        }

        if (flags & UV_UDP_MMSG_CHUNK) {
            // 批量收包的单条报文，不要 free buf
            if (nread > 0 && addr) {
                // 处理这条报文, 此时buf不能归还内存池，需要进行拷贝
                char* data = mNetThreadMemPoolMgr->allocPtr(nread);
                memcpy(data, buf->base, nread);
                mNetReceivePackageQueue.emplace_back(data, nread, nread);  //通过构造一个数据包在主线程归还内存到内存池
            }
            return;
        }

        if (flags & UV_UDP_MMSG_FREE) {
            // recvmmsg 收尾，释放整块 buffer
            //free(buf->base);
            assert(nread == 0 && "error: should no data to handle!");
            mNetThreadMemPoolMgr->freePtr(buf->base);
            //mNetReceivePackageQueue.emplace_back(MessageId::MSG_NONE, buf->base, buf->len, nread);  //通过构造一个数据包在主线程归还内存到内存池
            return;
        }
      
        static PeerAddr gPeerAddrConst;  //避免内存分配
        char ip[INET6_ADDRSTRLEN];
        int port;
        if (addr->sa_family == AF_INET) {
            struct sockaddr_in* sin = (struct sockaddr_in*)addr;
        
            uv_ip4_name(sin, ip, sizeof(ip));
            port = ntohs(sin->sin_port);

            gPeerAddrConst.family = AF_INET;
            memcpy(&gPeerAddrConst.addr.v4, sin, sizeof(sockaddr_in));

        }
        else if(addr->sa_family == AF_INET6){
            struct sockaddr_in6* sin6 = (struct sockaddr_in6*)addr;
            uv_ip6_name(sin6, ip, sizeof(ip));
            port = ntohs(sin6->sin6_port);
           
            gPeerAddrConst.family = AF_INET6;
            memcpy(&gPeerAddrConst.addr.v6, sin6, sizeof(sockaddr_in6));

        }

        //printf("Recv from %s:%d, len=%zd: %.*s\n", ip, port, nread, (int)nread, buf->base);
        

        auto itr = mConnectedUdpClient.find(gPeerAddrConst);
        if (itr != mConnectedUdpClient.end()) //处理已经连接的客户的消息
        {
            char* packetBuf = buf->base;
            if (packetBuf[0] == RELIABLE_CHANNEL)  //可靠信道
            {
                ikcp_input(itr->second.kcp, packetBuf + KCP_OUT_HEADER_SIZE, nread - 1);

                /* 尝试取出所有已重组完成的消息 */
                while (1) {
                    int size = ikcp_peeksize(itr->second.kcp);
                    if (size <= 0) break;
                    char* recv_buf = mNetThreadMemPoolMgr->allocPtr(size + 4);
                    int readLen = ikcp_recv(itr->second.kcp, recv_buf, size);
                    if (readLen <= 0)
                    {
                        mNetThreadMemPoolMgr->freePtr(recv_buf);
                        break;
                    }
                    mNetReceivePackageQueue.emplace_back(recv_buf, size, readLen);
                }

            }
            else if (packetBuf[0] == UN_RELIABLE_CHANNEL)  //不可靠信道
            {
                mNetReceivePackageQueue.emplace_back(buf->base, buf->len, nread);
            }
            else
            {
                printf("error udp recv channel :%d", packetBuf[0]);
            }
           
        }
        else
        {
            NetPackage package(buf->base, buf->len, nread);
            if (package.msgId == MessageId::MSG_C2S_UdpConnect)
            {
                UdpClient newClient;
                newClient.clientAddr = gPeerAddrConst;

                newClient.kcp = ikcp_create(gUniqueId++, newClient.clientData);

                newClient.timeoutTime = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - serverStartTime).count();
                newClient.timeoutTime += connectTimeOutTime;
                mToConnectUdpClient.push_back(newClient);

                uv_udp_send_t* req = new uv_udp_send_t();
                
                MainThreadCommand* cmd = new MainThreadCommand();
                cmd->data = new char[8];
                cmd->dataLen = 8;
                cmd->bFreeData = true;
                req->data = cmd;
                char* pData = cmd->data;
                static MessageId msgId = MessageId::MSG_S2C_UdpConnect;
                memcpy(pData, &msgId, sizeof(MessageId));
                pData += sizeof(MessageId);

                
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_udp_send(req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_cmd_done);
                if (r != 0) {
                    std::fprintf(stderr, "[client] CMD_UDP_SEND failed: %s\n", uv_strerror(r));
                    delete cmd;
                }
                //mToConnectUdpClient.insert()
            }

        }


        //free(buf->base);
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
     
        char* pData = mMainThreadMemPoolMgr->allocPtr(text.size());
        mToSendPackageQueue.emplace_back(pData, text.size(), true);
      
    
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
        std::lock_guard lock(mSendQueueMutex);
        
        //已经全部发送完成直接提交新队列
        if (mSendingPackageQueue.size() == 0)
        {
            if (mSendingPackageQueue.size() < mToSendPackageQueue.size())
                mSendingPackageQueue.reserve(mToSendPackageQueue.size() * 1.2);  //多分配内存防止重分配内存
            else if (mSendingPackageQueue.size() > mToSendPackageQueue.size() * 2)
            {
                std::vector<WriteRequest> newQueue;
                mSendingPackageQueue.swap(newQueue);  //释放多余内存
                mSendingPackageQueue.reserve(mToSendPackageQueue.size() * 1.2); 
            }
                
            //交换内存
            mSendingPackageQueue.swap(mToSendPackageQueue);
        }
        else
        {
            ////上一次提交的数据还没有被发送，不能通过交换内存直接提交，需要一个一个提交，自旋 500us 时间提交
            //auto startTime = std::chrono::steady_clock::now();
            //printf("Warn: MainThread try Wait Net Thread to send finish!");
            //while (true) {
            //    if (mSendingPackageQueue.size() == 0)
            //    {
            //        if (mSendingPackageQueue.size() < mToSendPackageQueue.size())
            //            mSendingPackageQueue.reserve(mToSendPackageQueue.size() * 1.2);  //多分配内存防止重分配内存
            //        else if (mSendingPackageQueue.size() > mToSendPackageQueue.size() * 2)
            //        {
            //            std::vector<WriteRequest> newQueue;
            //            mSendingPackageQueue.swap(newQueue);  //释放多余内存
            //            mSendingPackageQueue.reserve(mToSendPackageQueue.size() * 1.2);
            //        }

            //        //交换内存
            //        mSendingPackageQueue.swap(mToSendPackageQueue);
            //        break;
            //    }

            //    auto endTime = std::chrono::steady_clock::now();
            //    long long dt = std::chrono::duration_cast<std::chrono::microseconds>(endTime - startTime).count();
            //    if (dt > 500)
            //    {
            //        break;
            //    }

            //}
        }
        
 
        
     

        //主线程持有，主线程发送数据临时发送队列
        std::vector<WriteRequest> mToSendPackageQueue;
        //网络线程持有，正在发送的数据包队列，直接和主线程的队列交换内存
        std::vector< WriteRequest> mSendingPackageQueue;

    }

    bool ServerNetAppManager::handle_net_package(NetPackage& package)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: stop(), only can call in main thread!");


    
        return false;
    }

    void ServerNetAppManager::reuse_net_package(NetPackage& package)
    {
        assert(mainThreadId == std::this_thread::get_id() && "error: stop(), only can call in main thread!");
        
    }

    void ServerNetAppManager::_on_async_cmd(uv_async_t* h)
    {
     
        std::lock_guard<std::mutex> lk(mCommadMutex);

        for (size_t i = 0; i < mCommandVec.size(); i++)
        {
            // 在这里 uv_udp_send / uv_write 发送
            MainThreadCommand* cmd = mCommandVec.at(i);

            switch (cmd->cmdId)
            {
            case MainCommandID::CMD_TCP_SEND:
            {
                if (cmd->dataLen == 0 || cmd->data == nullptr)
                    break;
                uv_write_t* req = new uv_write_t();
                req->data = cmd;
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_write(req, reinterpret_cast<uv_stream_t*>(&m_tcp_socket), &buf, 1, on_tcp_send_cmd_done);
                if (r != 0) {
                    std::fprintf(stderr, "[client] uv_write failed: %s\n", uv_strerror(r));
                    delete cmd;
                }
            }
                break;
            case MainCommandID::CMD_UDP_SEND:
            {
                if (cmd->dataLen == 0 || cmd->data == nullptr)
                    break;
                uv_udp_send_t* req = new uv_udp_send_t();
                req->data = cmd;
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_udp_send(req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_cmd_done);
                if (r != 0) {
                    std::fprintf(stderr, "[client] CMD_UDP_SEND failed: %s\n", uv_strerror(r));
                    delete cmd;
                }
            }
                break;
            case MainCommandID::CMD_P2P_SEND:
            {
                if (cmd->dataLen == 0 || cmd->data == nullptr)
                    break;
                uv_udp_send_t* req = new uv_udp_send_t();
                req->data = cmd;
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_udp_send(req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_cmd_done);
                if (r != 0) {
                    std::fprintf(stderr, "[client] CMD_UDP_SEND failed: %s\n", uv_strerror(r));
                    delete cmd;
                }
            }
                break;
            case MainCommandID::CMD_STOP:
            {
                _close_all();
            }
                break;
            default:
                break;
            }
        }
        mCommandVec.clear();
       
    }

    void ServerNetAppManager::on_udp_connect()
    {

        uv_udp_send_t* req = new uv_udp_send_t();
      
        //int dataLen = 4;
        //char* data = new char[dataLen];
        //data[0] = 'h';
        //data[1] = 'i';
        //data[2] = 'c';
        //data[3] = '\0';

        //uv_buf_t buf = uv_buf_init(data, dataLen);
        //int r = uv_udp_send(req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_done);
        //if (r != 0) {
        //    std::fprintf(stderr, "[client] do_udp_connect() failed: %s\n", uv_strerror(r));
        //    delete[] data;
        //}

        ////开始接收数据
        //r = uv_udp_recv_start(&m_udp_socket, alloc_buffer, on_udp_recv_cb);
        //if (r != 0) {
        //    std::fprintf(stderr, "[client] uv_udp_recv_start failed: %s\n", uv_strerror(r));
        //}
    }

    void ServerNetAppManager::handle_udp_net_message(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* addr, unsigned flags)
    {

    }






    void ServerNetAppManager::_close_all()
    {
        //tcp socket停止接收数据
        uv_read_stop(reinterpret_cast<uv_stream_t*>(&m_tcp_socket));
        //udp socket停止接收数据
        uv_udp_recv_stop(&m_udp_socket);


        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_tcp_socket))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_tcp_socket), nullptr);
        }
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_udp_socket))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_udp_socket), nullptr);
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



    NetPackage::NetPackage(char* poolPtr, unsigned int buflen, unsigned int readlen) : pPoolPtr(poolPtr)
        , bufLen(buflen)
    {
        constexpr size_t header_size = sizeof(MessageId) + sizeof(unsigned int) + sizeof(unsigned int);
        //合法数据包
        if (readlen >= header_size)
        {
            msgId = *(MessageId*)poolPtr;
            poolPtr += sizeof(MessageId);
            pkgId = *(unsigned int*)poolPtr;
            poolPtr += sizeof(unsigned int);
            sendTick = *(unsigned int*)poolPtr;
            poolPtr += sizeof(unsigned int);
            pDataStart = poolPtr;
            dataLen = readlen - header_size;

        }
        else //不合法数据包
        {
            if (readlen >= sizeof(MessageId))
            {
                msgId = *(MessageId*)poolPtr;
                poolPtr += sizeof(MessageId);
                pDataStart = poolPtr;
                dataLen = readlen - sizeof(MessageId);
            }
            else
            {
                msgId = MessageId::MSG_NONE;
                pDataStart = poolPtr;
                dataLen = readlen;
            }
        }

    }

    NetPackage::NetPackage(MessageId id, char* poolPtr, unsigned int buflen, unsigned int readlen)
    {
        msgId = id;
        pPoolPtr = poolPtr;
        bufLen = buflen;
        pDataStart = poolPtr;
        dataLen = readlen;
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

