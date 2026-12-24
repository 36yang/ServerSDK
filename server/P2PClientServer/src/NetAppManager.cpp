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


namespace JXNet
{
	NetAppManager* NetAppManager::mInstance = nullptr;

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

        //kcp 内部缓冲区多留1字节给信道头
        ikcp_allocator(
            [](size_t size) -> void* {
                char* p = (char*)malloc(KCP_OUT_HEADER_SIZE + size);
                return p ? p + KCP_OUT_HEADER_SIZE : nullptr;
            },
            [](void* p) {
                if (p) free((char*)p - KCP_OUT_HEADER_SIZE);
            });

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
        }

        //async 句柄已就绪，主线程可以安全唤醒网络线程了；顺手排空启动前已投递的命令
        mAsyncReady.store(true);
        _on_async_cmd(&m_async);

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
            mNetThread = new std::thread(std::bind(&NetAppManager::net_thread_loop, this, std::placeholders::_1), this);
        }

        JXEngine::TaskManager::getInstance()->addTaskFunction(this, &NetAppManager::update);

        return true;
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
        char packet[HANDSHAKE_PACKET_SIZE] = { 0 };
        packet[0] = (char)HANDSHAKE_CHANNEL;

        UdpHandshake hs{};
        hs.msgId = msgId;
        hs.seq = mHandshakeSeq;
        hs.conv = conv;
        hs.result = (std::uint8_t)UdpConnectResult::OK;
        if (!session.empty())
            memcpy(hs.session, session.data(), session.size() > SESSION_STRING_LEN ? SESSION_STRING_LEN : session.size());
        memcpy(packet + KCP_OUT_HEADER_SIZE, &hs, sizeof(hs));

        send_udp_packet(packet, (int)sizeof(packet));
    }


    void NetAppManager::send_udp_packet(const void* data, int len)
    {
        if (data == nullptr || len <= 0 || len > MAX_PACKET_SIZE)
            return;

        char* sendData = new char[len];
        memcpy(sendData, data, (size_t)len);

        uv_udp_send_t* req = new uv_udp_send_t();
        req->data = sendData;
        uv_buf_t buf = uv_buf_init(sendData, (unsigned int)len);
        int r = uv_udp_send(req, &m_udp_socket, &buf, 1
            , reinterpret_cast<const sockaddr*>(&m_server_udp_addr), on_udp_send_buffer_done);
        if (r != 0) {
            std::fprintf(stderr, "[client] udp send failed: %s\n", uv_strerror(r));
            delete[] sendData;
            delete req;
        }
    }


    int NetAppManager::_kcp_output_cb(const char* buf, int len, ikcpcb* kcp, void* user)
    {
        if (user == nullptr || len <= 0 || len + KCP_OUT_HEADER_SIZE > MAX_PACKET_SIZE)
            return -1;

        char packet[MAX_PACKET_SIZE];
        packet[0] = (char)RELIABLE_CHANNEL;
        memcpy(packet + KCP_OUT_HEADER_SIZE, buf, (size_t)len);

        getInstance()->send_udp_packet(packet, len + KCP_OUT_HEADER_SIZE);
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

            char packet[KCP_OUT_HEADER_SIZE + sizeof(MessageId)];
            packet[0] = (char)UN_RELIABLE_CHANNEL;
            MessageId msgId = MessageId::MSG_Heartbeat;
            memcpy(packet + KCP_OUT_HEADER_SIZE, &msgId, sizeof(msgId));

            send_udp_packet(packet, (int)sizeof(packet));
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


    void NetAppManager::send_udp_data(const char* data, unsigned int dataLen, bool realible = false, bool freeData = false)
    {
        //std::lock_guard<std::mutex> lockguard(mCommadMutex);

        JXNet::MainSendCommand* cmd = new JXNet::MainSendCommand();
        cmd->data = (char*)data;
        cmd->dataLen = dataLen;
        cmd->cmdId = realible ? JXNet::MainCommandID::CMD_KCP_SEND : JXNet::MainCommandID::CMD_UDP_SEND;
        cmd->bFreeData = freeData;

        mSendCmdQueue.enqueue(cmd);

        //唤醒网络线程
       int r = uv_async_send(&m_async);
        assert(r == 0);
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
                    if (cmd->dataLen == 0 || cmd->data == nullptr || !bUdpConnected)
                    {
                        delete cmd;
                        break;
                    }

                    //不可靠信道：[信道][消息号][数据]
                    unsigned int totalLen = KCP_OUT_HEADER_SIZE + (unsigned int)sizeof(MessageId) + cmd->dataLen;
                    if (totalLen <= MAX_PACKET_SIZE)
                    {
                        char* sendData = new char[totalLen];
                        sendData[0] = (char)UN_RELIABLE_CHANNEL;
                        MessageId msgId = MessageId::MSG_NONE;
                        memcpy(sendData + KCP_OUT_HEADER_SIZE, &msgId, sizeof(msgId));
                        memcpy(sendData + KCP_OUT_HEADER_SIZE + sizeof(msgId), cmd->data, cmd->dataLen);

                        uv_udp_send_t* req = new uv_udp_send_t();
                        req->data = sendData;
                        uv_buf_t buf = uv_buf_init(sendData, totalLen);
                        int r = uv_udp_send(req, &m_udp_socket, &buf, 1
                            , reinterpret_cast<const sockaddr*>(&m_server_udp_addr), on_udp_send_buffer_done);
                        if (r != 0) {
                            std::fprintf(stderr, "[client] CMD_UDP_SEND failed: %s\n", uv_strerror(r));
                            delete[] sendData;
                            delete req;
                        }
                    }

                    delete cmd;
                    break;
                }
                case MainCommandID::CMD_KCP_SEND:
                {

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

        //命令已入队，uv_async就绪才唤醒；未就绪时网络线程启动后会主动排空一次命令队列
        if (mAsyncReady.load())
        {
            int r = uv_async_send(&m_async);
            assert(r == 0);
        }
    }

    void NetAppManager::disconnect()
    {
        //主线程入口：投递断开命令给网络线程执行
        MainSendCommand* cmd = new MainSendCommand();
        cmd->cmdId = MainCommandID::CMD_UDP_DISCONNECT;
        mSendCmdQueue.enqueue(cmd);

        if (mAsyncReady.load())
        {
            int r = uv_async_send(&m_async);
            assert(r == 0);
        }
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

