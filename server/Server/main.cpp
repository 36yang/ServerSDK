// Server.cpp : TCP(3656) / UDP(5636) 服务器，基于 libuv。
//

#include <uv.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include "sqlite3.h"
#include "src/ServerNetAppManager.h"
#include "src/DataManager.h"

namespace {

uv_loop_t* g_loop = nullptr;
sqlite3* g_db = nullptr;

// 每个 TCP 客户端的上下文
struct TcpClient {
    uv_tcp_t handle;
    std::string buffer;
};

// 异步写请求，持有待发送数据直到写完成
struct TcpWriteRequest {
    uv_write_t req;
    std::string data;
};

void alloc_buffer(uv_handle_t* /*handle*/, size_t suggested_size, uv_buf_t* buf) {
    buf->base = static_cast<char*>(std::malloc(suggested_size));
    buf->len = static_cast<decltype(buf->len)>(suggested_size);
}

void on_tcp_write_done(uv_write_t* req, int status) {
    TcpWriteRequest* wr = static_cast<TcpWriteRequest*>(req->data);
    if (status < 0) {
        std::fprintf(stderr, "[TCP] write failed: %s\n", uv_strerror(status));
    }
    delete wr;
}

void send_tcp_text(uv_stream_t* stream, const std::string& text) {
    TcpWriteRequest* wr = new TcpWriteRequest();
    wr->data = text;
    wr->req.data = wr;

    uv_buf_t buf = uv_buf_init(&wr->data[0], static_cast<unsigned int>(wr->data.size()));
    int r = uv_write(&wr->req, stream, &buf, 1, on_tcp_write_done);
    if (r != 0) {
        std::fprintf(stderr, "[TCP] uv_write failed: %s\n", uv_strerror(r));
        delete wr;
    }
}

std::string current_timestamp() {
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);

    char text[32] = {0};
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
    return std::string(text);
}

// 数据库文件与可执行文件放在同一目录，避免依赖运行时工作目录
std::string database_path() {
    char path[512] = {0};
    size_t size = sizeof(path);
    if (uv_exepath(path, &size) == 0) {
        std::string exe(path, size);
        std::string::size_type pos = exe.find_last_of("\\/");
        if (pos != std::string::npos) {
            return exe.substr(0, pos + 1) + "server.db";
        }
    }
    return "server.db";
}

bool init_database() {
    std::string db_path = database_path();
    int rc = sqlite3_open(db_path.c_str(), &g_db);
    if (rc != SQLITE_OK) {
        std::fprintf(stderr, "[DB] open '%s' failed: %s\n", db_path.c_str(), sqlite3_errmsg(g_db));
        sqlite3_close(g_db);
        g_db = nullptr;
        return false;
    }

    const char* sql =
        "CREATE TABLE IF NOT EXISTS users ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "username TEXT NOT NULL UNIQUE,"
        "password TEXT NOT NULL,"
        "created_at TEXT NOT NULL);";

    char* error = nullptr;
    rc = sqlite3_exec(g_db, sql, nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        std::fprintf(stderr, "[DB] create table failed: %s\n",
                     error != nullptr ? error : sqlite3_errmsg(g_db));
        sqlite3_free(error);
        return false;
    }

    std::printf("[DB] using %s\n", db_path.c_str());
    return true;
}

void handle_register1(uv_stream_t* stream, const std::string& args) {
    std::string::size_type separator = args.find(' ');
    if (separator == std::string::npos) {
        send_tcp_text(stream, "REGISTER FAIL format: REGISTER <username> <password>\n");
        return;
    }

    std::string username = args.substr(0, separator);
    std::string password = args.substr(separator + 1);
    while (!password.empty() && password.back() == ' ') {
        password.pop_back();
    }

    if (username.empty() || password.empty()) {
        send_tcp_text(stream, "REGISTER FAIL username and password are required\n");
        return;
    }

    const char* sql = "INSERT INTO users(username, password, created_at) VALUES(?, ?, ?);";
    sqlite3_stmt* stmt = nullptr;
    int rc = sqlite3_prepare_v2(g_db, sql, -1, &stmt, nullptr);
    if (rc != SQLITE_OK) {
        std::fprintf(stderr, "[DB] prepare failed: %s\n", sqlite3_errmsg(g_db));
        send_tcp_text(stream, "REGISTER FAIL database error\n");
        return;
    }

    std::string created_at = current_timestamp();
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, password.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, created_at.c_str(), -1, SQLITE_TRANSIENT);

    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);

    if (rc == SQLITE_DONE) {
        std::printf("[DB] registered '%s' at %s\n", username.c_str(), created_at.c_str());
        send_tcp_text(stream, "REGISTER OK " + username + " " + created_at + "\n");
    } else if (rc == SQLITE_CONSTRAINT) {
        send_tcp_text(stream, "REGISTER FAIL username already exists\n");
    } else {
        std::fprintf(stderr, "[DB] insert failed: %s\n", sqlite3_errmsg(g_db));
        send_tcp_text(stream, "REGISTER FAIL database error\n");
    }
}

void handle_line1(TcpClient* client, const std::string& line) {
    uv_stream_t* stream = reinterpret_cast<uv_stream_t*>(&client->handle);
    std::printf("[TCP] recv line: %s\n", line.c_str());

    if (line.rfind("REGISTER ", 0) == 0) {
        handle_register1(stream, line.substr(9));
    } else {
        // 非注册指令保持原有回显行为
        send_tcp_text(stream, "[tcp echo] " + line + "\n");
    }
}

void on_tcp_client_closed1(uv_handle_t* handle) {
    TcpClient* client = static_cast<TcpClient*>(handle->data);
    std::printf("[TCP] client disconnected\n");
    delete client;
}

void on_tcp_read1(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
    TcpClient* client = static_cast<TcpClient*>(stream->data);
    if (nread > 0) {
        client->buffer.append(buf->base, static_cast<size_t>(nread));

        // 防止超长行占满内存
        if (client->buffer.size() > 64 * 1024) {
            std::fprintf(stderr, "[TCP] line too long, closing client\n");
            uv_close(reinterpret_cast<uv_handle_t*>(stream), on_tcp_client_closed1);
            std::free(buf->base);
            return;
        }

        // 按行处理，解决 TCP 粘包/拆包问题
        std::string::size_type pos;
        while ((pos = client->buffer.find('\n')) != std::string::npos) {
            std::string line = client->buffer.substr(0, pos);
            client->buffer.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (!line.empty()) {
                handle_line1(client, line);
            }
        }
    } else if (nread < 0) {
        if (nread != UV_EOF) {
            std::fprintf(stderr, "[TCP] read failed: %s\n", uv_strerror(static_cast<int>(nread)));
        }
        uv_close(reinterpret_cast<uv_handle_t*>(stream), on_tcp_client_closed1);
    }
    std::free(buf->base);
}

void on_new_tcp_connection1(uv_stream_t* server, int status) {
    if (status < 0) {
        std::fprintf(stderr, "[TCP] accept failed: %s\n", uv_strerror(status));
        return;
    }

    TcpClient* client = new TcpClient();
    uv_tcp_init(g_loop, &client->handle);
    client->handle.data = client;

    if (uv_accept(server, reinterpret_cast<uv_stream_t*>(&client->handle)) != 0) {
        uv_close(reinterpret_cast<uv_handle_t*>(&client->handle), on_tcp_client_closed1);
        return;
    }

    sockaddr_storage peer{};
    int peer_len = static_cast<int>(sizeof(peer));
    if (uv_tcp_getpeername(&client->handle, reinterpret_cast<sockaddr*>(&peer), &peer_len) == 0) {
        char ip[64] = {0};
        int port = 0;
        if (peer.ss_family == AF_INET) {
            sockaddr_in* addr4 = reinterpret_cast<sockaddr_in*>(&peer);
            uv_ip4_name(addr4, ip, sizeof(ip));
            port = ntohs(addr4->sin_port);
        } else if (peer.ss_family == AF_INET6) {
            sockaddr_in6* addr6 = reinterpret_cast<sockaddr_in6*>(&peer);
            uv_ip6_name(addr6, ip, sizeof(ip));
            port = ntohs(addr6->sin6_port);
        }
        std::printf("[TCP] client connected: %s:%d\n", ip, port);
    }

    int r = uv_read_start(reinterpret_cast<uv_stream_t*>(&client->handle), alloc_buffer, on_tcp_read1);
    if (r != 0) {
        std::fprintf(stderr, "[TCP] uv_read_start failed: %s\n", uv_strerror(r));
        uv_close(reinterpret_cast<uv_handle_t*>(&client->handle), on_tcp_client_closed1);
    }
}

void on_udp_send_done1(uv_udp_send_t* req, int status) {
    std::string* data = static_cast<std::string*>(req->data);
    if (status < 0) {
        std::fprintf(stderr, "[UDP] send failed: %s\n", uv_strerror(status));
    }
    delete data;
    delete req;
}

void on_udp_read1(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf,
                 const sockaddr* addr, unsigned int /*flags*/) {
    if (nread > 0 && addr != nullptr) {
        char ip[64] = {0};
        int port = 0;
        if (addr->sa_family == AF_INET) {
            const sockaddr_in* addr4 = reinterpret_cast<const sockaddr_in*>(addr);
            uv_ip4_name(addr4, ip, sizeof(ip));
            port = ntohs(addr4->sin_port);
        } else if (addr->sa_family == AF_INET6) {
            const sockaddr_in6* addr6 = reinterpret_cast<const sockaddr_in6*>(addr);
            uv_ip6_name(addr6, ip, sizeof(ip));
            port = ntohs(addr6->sin6_port);
        }

        std::string payload(buf->base, static_cast<size_t>(nread));
        std::printf("[UDP] recv %zd bytes from %s:%d: %s\n", nread, ip, port, payload.c_str());

        // libuv 会把 addr 拷贝进发送请求，这里只需保证 payload 在发送完成前有效
        std::string* reply = new std::string("[udp echo] " + payload);
        uv_udp_send_t* req = new uv_udp_send_t();
        req->data = reply;
        uv_buf_t out = uv_buf_init(&(*reply)[0], static_cast<unsigned int>(reply->size()));
        int r = uv_udp_send(req, handle, &out, 1, addr, on_udp_send_done1);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] uv_udp_send failed: %s\n", uv_strerror(r));
            delete reply;
            delete req;
        }
    } else if (nread < 0) {
        std::fprintf(stderr, "[UDP] read failed: %s\n", uv_strerror(static_cast<int>(nread)));
    }
    std::free(buf->base);
}

}  // namespace

int main() {

#if 0
    {
        uv_loop_t* loop = uv_default_loop();
        g_loop = loop;

        if (!init_database()) {
            return 1;
        }

        // TCP 服务器：监听 0.0.0.0:3656
        uv_tcp_t tcp_server;
        uv_tcp_init(loop, &tcp_server);

        sockaddr_in tcp_addr{};
        uv_ip4_addr("0.0.0.0", 3656, &tcp_addr);
        int r = uv_tcp_bind(&tcp_server, reinterpret_cast<const sockaddr*>(&tcp_addr), 0);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] bind 0.0.0.0:3656 failed: %s\n", uv_strerror(r));
            return 1;
        }
        r = uv_listen(reinterpret_cast<uv_stream_t*>(&tcp_server), 128, on_new_tcp_connection);
        if (r != 0) {
            std::fprintf(stderr, "[TCP] listen failed: %s\n", uv_strerror(r));
            return 1;
        }
        std::printf("[TCP] listening on 0.0.0.0:3656\n");

        // UDP 服务器：监听 0.0.0.0:5636
        uv_udp_t udp_server;
        uv_udp_init(loop, &udp_server);

        sockaddr_in udp_addr{};
        uv_ip4_addr("0.0.0.0", 5636, &udp_addr);
        r = uv_udp_bind(&udp_server, reinterpret_cast<const sockaddr*>(&udp_addr), 0);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] bind 0.0.0.0:5636 failed: %s\n", uv_strerror(r));
            return 1;
        }
        r = uv_udp_recv_start(&udp_server, alloc_buffer, on_udp_read);
        if (r != 0) {
            std::fprintf(stderr, "[UDP] recv_start failed: %s\n", uv_strerror(r));
            return 1;
        }
        std::printf("[UDP] listening on 0.0.0.0:5636\n");

        std::printf("Press Ctrl+C to stop.\n");
        uv_run(loop, UV_RUN_DEFAULT);

        uv_loop_close(loop);
        if (g_db != nullptr) {
            sqlite3_close(g_db);
            g_db = nullptr;
        }
    }
#endif // 0
    std::string databasePath = database_path();
    JXNet::DataManager::getInstance()->start(databasePath);

    JXNet::ServerNetAppManager::getInstance()->start(3656, 5636);

    JXNet::NetPackage netPackage;
    while (true)
    {
        Sleep(1);
        while (JXNet::ServerNetAppManager::getInstance()->handle_net_package(netPackage))
        {
            //解析网络数据包
            switch (netPackage.msgId)
            {
            case JXNet::MessageId::MSG_Heartbeat:

            default:
                std::printf("[Server] recv msgId=%d, len=%u\n", (int)netPackage.msgId, (unsigned)netPackage.dataLen);
                break;
            }




            //归还内存到网络线程复用
            JXNet::ServerNetAppManager::getInstance()->reuse_net_package(netPackage);
        }





    }


    return 0;
}
