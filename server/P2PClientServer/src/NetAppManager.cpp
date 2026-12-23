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
   

	NetAppManager::NetAppManager() : mUdpConnectTimes(1)
	{
        JXEngine::EventManager::getInstance()->addEventListener(this, &NetAppManager::on_connect_msg, (int)MessageId::MSG_S2C_UdpConnect);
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
uv_connect_t connect_req;
r = uv_tcp_connect(&connect_req, &m_tcp_socket, reinterpret_cast<const sockaddr*>(&m_server_addr), on_connect);
if (r != 0) {
    std::fprintf(stderr, "[client] uv_tcp_connect failed: %s\n", uv_strerror(r));
    //return false;
}

// 连接阶段的超时保护
uv_timer_init(loop, &m_timer);
uv_timer_start(&m_timer, on_timer, 5000, 0);



r = uv_async_init(loop, &m_async, on_async_cmd);
if (r != 0) {
    std::fprintf(stderr, "[client] uv_async_init failed: %s\n", uv_strerror(r));
}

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

    void NetAppManager::update_udp_connect(float dtime, void* data)
    {

        if (mUdpConnectTimes >= 3)
        {
            printf("error:udp connected failed!");
            JXEngine::EventManager::getInstance()->emitEvent(1, nullptr);
            return;
        }

        mUdpConnectTimes++;

        do_udp_connect();
    }

    bool NetAppManager::start(int tcpPort, int udpPort)
    {
        //初始化网络线程接收数据的内存池，接收数据写入的内存从这申请，内存池队列，必须从主线程初始化和入队,默认初始化6M,每一个都是单独分配可以独立释放
        for (size_t i = 0; i < 4000; i++)  //大约6M->4468
        {
            ShareMemoryData data;
            data.memPtr = (char*)malloc(1408);
            while (data.memPtr == nullptr)
            {
                data.memPtr = (char*)malloc(1408);
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
            data.dataLen = 1408;
            mRecvDataMemoryQueue.enqueue(data);
        }


        if (!mNetThread)
        {
            mNetThread = new std::thread(std::bind(&NetAppManager::net_thread_loop, this, std::placeholders::_1), this);
        }

        JXEngine::TaskManager::getInstance()->addTaskFunction(this, &NetAppManager::update);

        return true;
    }



    bool NetAppManager::on_connect_msg(int eventType, void* package)
    {
        if (eventType != (int)MessageId::MSG_S2C_UdpConnect)
            return true;

        NetPackage* pkg = (NetPackage*)package;
       



        return false; //停止消息分发
    }

    void NetAppManager::stop()
    {
        JXEngine::TaskManager::getInstance()->removeTaskFunction(this, &NetAppManager::update);

        uv_async_send(&m_async);
    }




    void NetAppManager::_alloc_udp_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf)
    {
        ShareMemoryData shareData;
        if (mRecvDataMemoryQueue.try_dequeue<ShareMemoryData>(shareData))
        {
            //注意这里len可能小于suggested_size, 只能接收小于1400字节大小的udp包
            buf->base = shareData.memPtr;
            buf->len = shareData.dataLen;
            buf->len |= 0x80000000;  //首位设置成1表示内存池分配不用释放
        }
        else
        {
            buf->base = static_cast<char*>(std::malloc(suggested_size));
            buf->len = suggested_size;
        }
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
            // stdin 被重定向时无法使用 uv_tty，自动发送两条消息便于演示/自动化验证
            stdin_is_tty = false;
            send_text("Hello from P2PClientServer\n");
            send_text("ping\n");
            uv_timer_start(&m_timer, on_timer, 1500, 0);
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
        if (nread < 0) {
            fprintf(stderr, "recv error: %s\n", uv_strerror(nread));
            //不再释放从内存池中复用
            //if(buf->base)
            //    free(buf->base);
            NetPackage package(MessageId::MSG_NONE, buf->base, buf->len);
            mNetPackageQueue.enqueue(package);  //通过构造一个数据包在主线程归还内存到内存池
            return;
        }
        if (nread == 0) {
            //可以直接释放，不再复用
            if(buf->base)
                free(buf->base);
            return;
        }
      
        if (flags & UV_UDP_PARTIAL) {
            fprintf(stderr, "truncated udp packet, drop\n");
            // 看是否是 mmsg chunk 决定要不要释放
            if (!(flags & UV_UDP_MMSG_CHUNK)) {
                //不再释放从内存池中复用
                //free(buf->base);
                NetPackage package(MessageId::MSG_NONE, buf->base, buf->len);
                mNetPackageQueue.enqueue(package);  //通过构造一个数据包在主线程归还内存到内存池
            }
            return;
        }

        if (flags & UV_UDP_MMSG_CHUNK) {
            // 批量收包的单条报文，不要 free buf
            if (nread > 0 && addr) {
                // 处理这条报文, 此时buf不能归还内存池，需要进行拷贝
                char* data = (char*)malloc(nread);
                memcpy(data, buf->base, nread);
                NetPackage package(data, nread);
                mNetPackageQueue.enqueue(package);
            }
            return;
        }

        if (flags & UV_UDP_MMSG_FREE) {
            // recvmmsg 收尾，释放整块 buffer
            //free(buf->base);
            NetPackage package(MessageId::MSG_NONE, buf->base, buf->len);
            mNetPackageQueue.enqueue(package);  //通过构造一个数据包在主线程归还内存到内存池
            return;
        }
      

        char ip[INET6_ADDRSTRLEN];
        int port;
        if (addr->sa_family == AF_INET) {
            struct sockaddr_in* sin = (struct sockaddr_in*)addr;
            uv_ip4_name(sin, ip, sizeof(ip));
            port = ntohs(sin->sin_port);
        }
        else {
            struct sockaddr_in6* sin6 = (struct sockaddr_in6*)addr;
            uv_ip6_name(sin6, ip, sizeof(ip));
            port = ntohs(sin6->sin6_port);
        }

        printf("Recv from %s:%d, len=%zd: %.*s\n", ip, port, nread, (int)nread, buf->base);
        
        NetPackage package(buf->base, buf->len);
        mNetPackageQueue.enqueue(package);
        //free(buf->base);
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


    void NetAppManager::send_udp_data(const char* data, unsigned int dataLen, bool freeData /*= true*/)
    {
        //std::lock_guard<std::mutex> lockguard(mCommadMutex);

        JXNet::MainSendCommand* cmd = new JXNet::MainSendCommand();
        cmd->data = (char*)data;
        cmd->dataLen = dataLen;
        cmd->cmdId = JXNet::MainCommandID::CMD_UDP_SEND;
        cmd->bFreeData = freeData;

        mSendCmdQueue.enqueue(cmd);

        //唤醒网络线程
       int r = uv_async_send(&m_async);
        assert(r == 0);
    }

    void NetAppManager::handle_net_package()
    {

        NetPackage package(MessageId::MSG_NONE, nullptr, 0);
        if (mNetPackageQueue.try_dequeue(package))
        {
            printf("MessageId:%d\n", package.msgId);

            if (package.msgId != MessageId::MSG_NONE )
            {
                assert((int)package.msgId < 65535 && "error: msgId invalide!");
                //网络消息分发出去做解析处理
                JXEngine::EventManager::getInstance()->emitEvent((int)package.msgId, &package, JXEngine::EventManager::EmitImmediately);
            }


            //网络包处理完成之后内存复用
            ShareMemoryData memData;
            memData.memPtr = package.pPoolPtr;
            memData.dataLen = package.totalLen;
            
            //归还到内存池复用，这里会自动增加内存池
            mRecvDataMemoryQueue.emplace(memData);
          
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
                    if (cmd->dataLen == 0 || cmd->data == nullptr)
                        break;
                    uv_udp_send_t* req = new uv_udp_send_t();
                    req->data = cmd;
                    uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                    int r = uv_udp_send(req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_done);
                    if (r != 0) {
                        std::fprintf(stderr, "[client] CMD_UDP_SEND failed: %s\n", uv_strerror(r));
                        delete cmd;
                    }
                    break;
                }
                case MainCommandID::CMD_P2P_SEND:
                {
                    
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

        if (mUdpConnectTimes > 3)
            mUdpConnectTimes = 1;

        MainSendCommand* cmd = createMainSendCommand(MainCommandID::CMD_UDP_SEND);

        char* data = cmd->data;
        data[0] = UN_RELIABLE_CHANNEL; //不可靠信道
        data += KCP_OUT_HEADER_SIZE;
        unsigned short msgId = htons((unsigned short)MessageId::MSG_C2S_UdpConnect); //转成网络字节序
        memcmp(data, &msgId, sizeof(unsigned short));
        data += sizeof(unsigned short);
        
        data[0] = 'h';
        data[1] = 'i';
        data[2] = 'c';
        data[3] = '\0';
        data += 4;
        cmd->dataLen = data - cmd->data;

        sendMainCommand(cmd);
        
        JXEngine::TaskManager::getInstance()->removeTaskFunction(this, &NetAppManager::update_udp_connect);
        //3秒后如果没收到连接返回则重新执行连接
        JXEngine::TaskManager::getInstance()->addTaskFunction(this, &NetAppManager::update_udp_connect, 1, 3.0f, 0);
       
    }






    void NetAppManager::_close_all()
    {
        //tcp socket停止接收数据
        uv_read_stop(reinterpret_cast<uv_stream_t*>(&m_tcp_socket));
        //udp socket停止接收数据
        uv_udp_recv_stop(&m_udp_socket);

        if (stdin_is_tty && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_stdin_tty))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_stdin_tty), nullptr);
        }
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_timer))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_timer), nullptr);
        }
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

