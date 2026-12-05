// P2PClientServer.cpp : TCP 客户端，基于 libuv 连接 Server 的 3656 端口。
//

#include <uv.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

uv_loop_t* g_loop = nullptr;
uv_tcp_t g_socket;
uv_tty_t g_stdin_tty;
uv_timer_t g_timer;

bool g_connected = false;
bool g_stdin_is_tty = false;

// 异步写请求，持有待发送数据直到写完成
struct WriteRequest {
    uv_write_t req;
    std::string data;
};

void alloc_buffer(uv_handle_t* /*handle*/, size_t suggested_size, uv_buf_t* buf) {
    buf->base = static_cast<char*>(std::malloc(suggested_size));
    buf->len = static_cast<decltype(buf->len)>(suggested_size);
}

void close_all() {
    if (g_stdin_is_tty && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&g_stdin_tty))) {
        uv_close(reinterpret_cast<uv_handle_t*>(&g_stdin_tty), nullptr);
    }
    if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&g_timer))) {
        uv_close(reinterpret_cast<uv_handle_t*>(&g_timer), nullptr);
    }
    if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&g_socket))) {
        uv_close(reinterpret_cast<uv_handle_t*>(&g_socket), nullptr);
    }
}

void on_write_done(uv_write_t* req, int status) {
    WriteRequest* wr = static_cast<WriteRequest*>(req->data);
    if (status < 0) {
        std::fprintf(stderr, "[client] write failed: %s\n", uv_strerror(status));
    }
    delete wr;
}

void send_text(const std::string& text) {
    WriteRequest* wr = new WriteRequest();
    wr->data = text;
    wr->req.data = wr;

    uv_buf_t buf = uv_buf_init(&wr->data[0], static_cast<unsigned int>(wr->data.size()));
    int r = uv_write(&wr->req, reinterpret_cast<uv_stream_t*>(&g_socket), &buf, 1, on_write_done);
    if (r != 0) {
        std::fprintf(stderr, "[client] uv_write failed: %s\n", uv_strerror(r));
        delete wr;
    }
}

void on_timer(uv_timer_t* /*handle*/) {
    if (!g_connected) {
        std::fprintf(stderr, "[client] connect timeout\n");
    } else {
        std::printf("[client] communication finished\n");
    }
    close_all();
}

void on_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf) {
    if (nread > 0) {
        std::string payload(buf->base, static_cast<size_t>(nread));
        std::printf("[client] recv: %s\n", payload.c_str());
    } else if (nread < 0) {
        if (nread != UV_EOF) {
            std::fprintf(stderr, "[client] read failed: %s\n", uv_strerror(static_cast<int>(nread)));
        }
        std::printf("[client] connection closed\n");
        close_all();
    }
    std::free(buf->base);
}

void on_stdin_read(uv_stream_t* /*stream*/, ssize_t nread, const uv_buf_t* buf) {
    if (nread > 0) {
        std::string line(buf->base, static_cast<size_t>(nread));
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
            line.pop_back();
        }
        if (!line.empty()) {
            if (line == "quit" || line == "exit") {
                close_all();
            } else {
                send_text(line + "\n");
            }
        }
    } else if (nread < 0) {
        uv_close(reinterpret_cast<uv_handle_t*>(&g_stdin_tty), nullptr);
    }
    std::free(buf->base);
}

void on_connect(uv_connect_t* /*req*/, int status) {
    if (status < 0) {
        std::fprintf(stderr, "[client] connect 127.0.0.1:3656 failed: %s\n", uv_strerror(status));
        close_all();
        return;
    }

    g_connected = true;
    uv_timer_stop(&g_timer);
    std::printf("[client] connected to 127.0.0.1:3656\n");
    uv_read_start(reinterpret_cast<uv_stream_t*>(&g_socket), alloc_buffer, on_read);

    if (uv_tty_init(g_loop, &g_stdin_tty, 0, 1) == 0) {
        g_stdin_is_tty = true;
        uv_tty_set_mode(&g_stdin_tty, UV_TTY_MODE_NORMAL);
        uv_read_start(reinterpret_cast<uv_stream_t*>(&g_stdin_tty), alloc_buffer, on_stdin_read);
        std::printf("[client] type a message and press Enter, 'quit' to exit\n");
    } else {
        // stdin 被重定向时无法使用 uv_tty，自动发送两条消息便于演示/自动化验证
        g_stdin_is_tty = false;
        send_text("Hello from P2PClientServer\n");
        send_text("ping\n");
        uv_timer_start(&g_timer, on_timer, 1500, 0);
    }
}

}  // namespace

int main() {
    uv_loop_t* loop = uv_default_loop();
    g_loop = loop;

    uv_tcp_init(loop, &g_socket);

    sockaddr_in addr{};
    uv_ip4_addr("127.0.0.1", 3656, &addr);

    uv_connect_t connect_req;
    int r = uv_tcp_connect(&connect_req, &g_socket,
                           reinterpret_cast<const sockaddr*>(&addr), on_connect);
    if (r != 0) {
        std::fprintf(stderr, "[client] uv_tcp_connect failed: %s\n", uv_strerror(r));
        return 1;
    }

    // 连接阶段的超时保护
    uv_timer_init(loop, &g_timer);
    uv_timer_start(&g_timer, on_timer, 5000, 0);

    uv_run(loop, UV_RUN_DEFAULT);

    uv_loop_close(loop);
    return 0;
}
