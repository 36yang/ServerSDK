/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:20:49
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:20:49
 */

//#include <cerrno>


#include "NetAppManager.h"
#include "TaskManager.h"

#include <functional>


namespace JXNet
{
	NetAppManager* NetAppManager::mInstance = nullptr;


    void alloc_buffer(uv_handle_t* /*handle*/, size_t suggested_size, uv_buf_t* buf) {
        buf->base = static_cast<char*>(std::malloc(suggested_size));
        buf->len = static_cast<decltype(buf->len)>(suggested_size);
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
        MainThreadCommand* cmd = static_cast<MainThreadCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_tcp_send_done() failed: %s\n", uv_strerror(status));
        }
        delete cmd;
    }

    void on_udp_send_done(uv_udp_send_t* req, int status)
    {
        MainThreadCommand* cmd = static_cast<MainThreadCommand*>(req->data);
        if (status < 0) {
            std::fprintf(stderr, "[client] on_tcp_send_done() failed: %s\n", uv_strerror(status));
        }
        delete cmd;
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

        uv_tcp_init(loop, &m_tcp_socket);
        uv_udp_init(loop, &m_udp_socket);
        uv_udp_init(loop, &m_udp_p2pSocket);// p2p

        sockaddr_in local_addr{};
        uv_ip4_addr("127.0.0.1", 0, &local_addr);    //本地端口填0，系统随机分配端口
        int len = sizeof(local_addr);

        uv_tcp_bind(&m_tcp_socket, reinterpret_cast<const sockaddr*>(&local_addr), 0);
        //获取刚才绑定的地址，得到系统分配的随机端口
        uv_tcp_getsockname(&m_tcp_socket, reinterpret_cast<sockaddr*>(&local_addr), &len);
        //udp绑定到同一个本地端口
        uv_udp_bind(&m_udp_socket, reinterpret_cast<const sockaddr*>(&local_addr), 0);

    
        uv_ip4_addr("127.0.0.1", 3656, &m_server_addr);
        uv_connect_t connect_req;
        int r = uv_tcp_connect(&connect_req, &m_tcp_socket, reinterpret_cast<const sockaddr*>(&m_server_addr), on_connect);
        if (r != 0) {
            std::fprintf(stderr, "[client] uv_tcp_connect failed: %s\n", uv_strerror(r));
            //return false;
        }



        uv_ip4_addr("127.0.0.1", 0, &local_addr);    //本地端口填0，系统随机分配端口
        //用于p2p通信的socket绑定到本地
        uv_udp_bind(&m_udp_p2pSocket, reinterpret_cast<const sockaddr*>(&local_addr), 0);
        //获取刚才绑定的地址，得到系统分配的随机端口，需要将端口给其它用户进行NAT打洞连接
        uv_tcp_getsockname(&m_tcp_socket, reinterpret_cast<sockaddr*>(&local_addr), &len);
        m_p2p_port = local_addr.sin_port;


        // 连接阶段的超时保护
        uv_timer_init(loop, &m_timer);
        uv_timer_start(&m_timer, on_timer, 5000, 0);


        //会阻塞进入网络事件循环，不占用cpu，内核事件驱动
        uv_run(loop, UV_RUN_DEFAULT);    //UV_RUN_ONCE  UV_RUN_NOWAIT

        uv_loop_close(loop);
        uv_loop_delete(loop);
        m_loop = nullptr;
    }



	void NetAppManager::update(float dtime)
	{
		
		
	}

	bool NetAppManager::start(int tcpPort, int udpPort)
	{

        if (!mNetThread)
        {
            mNetThread = new std::thread(std::bind(&NetAppManager::net_thread_loop, this, std::placeholders::_1), this);
        }

		
		
		return true;
	}

    void NetAppManager::stop()
    {
        uv_async_send(&m_async);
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
        uv_read_start(reinterpret_cast<uv_stream_t*>(&m_tcp_socket), alloc_buffer, on_read);


        //tcp已经连接成功，尝试udp连接使用自定义的协议
        do_udp_connect();


        if (uv_tty_init(m_loop, &m_stdin_tty, 0, 1) == 0) {
            stdin_is_tty = true;
            uv_tty_set_mode(&m_stdin_tty, UV_TTY_MODE_NORMAL);
            uv_read_start(reinterpret_cast<uv_stream_t*>(&m_stdin_tty), alloc_buffer, on_stdin_read);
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
        std::free(buf->base);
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
        std::free(buf->base);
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

    void NetAppManager::_on_async_cmd(uv_async_t* h)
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
                uv_write_t req;
                req.data = cmd;
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_write(&req, reinterpret_cast<uv_stream_t*>(&m_tcp_socket), &buf, 1, on_tcp_send_done);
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
                uv_udp_send_t req;
                req.data = cmd;
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_udp_send(&req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_done);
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
                uv_udp_send_t req;
                req.data = cmd;
                uv_buf_t buf = uv_buf_init(cmd->data, cmd->dataLen);
                int r = uv_udp_send(&req, &m_udp_p2pSocket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_done);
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

    void NetAppManager::do_udp_connect()
    {

        uv_udp_send_t req;
      
        int dataLen = 4;
        char* data = new char[dataLen];
        data[0] = 'h';
        data[1] = 'i';
        data[2] = 'c';
        data[3] = '\0';

        uv_buf_t buf = uv_buf_init(data, dataLen);
        int r = uv_udp_send(&req, &m_udp_socket, &buf, 1, reinterpret_cast<const sockaddr*>(&m_server_addr), on_udp_send_done);
        if (r != 0) {
            std::fprintf(stderr, "[client] do_udp_connect() failed: %s\n", uv_strerror(r));
            delete[] data;
        }
        
    }






    void NetAppManager::_close_all()
    {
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
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&m_udp_p2pSocket))) {
            uv_close(reinterpret_cast<uv_handle_t*>(&m_udp_p2pSocket), nullptr);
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


} //namespace JXNet

