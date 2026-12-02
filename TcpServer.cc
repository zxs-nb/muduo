#include "TcpServer.h"
#include "Logger.h"
#include "TcpConnection.h"

#include <memory>

static EventLoop* CheckLoopNotNull(EventLoop* loop)
{
    if (loop == nullptr) {
        LOG_FATAL("%s:%s:%d TcpServer loop is null!\n", __FILE__, __FUNCTION__, __LINE__);
    }
    return loop;
}

TcpServer::TcpServer(EventLoop *loop, 
                const InetAddress &listenAddr, 
                const std::string& nameArg,
                Option option)
                : loop_(CheckLoopNotNull(loop))
                , ipPort_(listenAddr.toIpPort())
                , name_(nameArg)
                , acceptor_(std::make_unique<Acceptor>(loop_, listenAddr, option == kReusePort))
                , threadPool_(std::make_shared<EventLoopThreadPool>(loop_, name_))
                , connectionCallback_()
                , messageCallback_()
                , started_(0)
                , nextConnId_(1)
{
    //当有新连接到来时，会执行该回调
    acceptor_->setNewConnectionCallback(
        [this](int sockfd, const InetAddress &peerAddr)
        {
            newConnection(sockfd, peerAddr);
        });
}

TcpServer::~TcpServer()
{
    for (auto &item : connections_) {
        TcpConnectionPtr conn(item.second);//局部强智能指针，出右括号可自动释放TcpConnection对象
        item.second.reset();
        conn->getLoop()->runInLoop([conn]() {
            conn->connectDestroyed();
        });
    }
}

//有一个新的客户端连接，acceptor会执行这个回调操作
void TcpServer::newConnection(int sockfd, const InetAddress &peerAddr)
{
    //轮询算法，选择一个subLoop，来管理channel
    EventLoop *ioloop = threadPool_->getNextLoop();

    char buf[64] = {0};
    ::snprintf(buf, sizeof(buf), "-%s#%d", ipPort_.c_str(), nextConnId_);
    ++nextConnId_; // 这里没有设置为原子类是因为其只在mainloop中执行 不涉及线程安全问题
    std::string connName = name_ + buf;

    LOG_INFO("TcpServer::newConnection [%s] - new connection [%s] from %s\n",
             name_.c_str(), connName.c_str(), peerAddr.toIpPort().c_str());
    
    // 通过sockfd获取其绑定的本机的ip地址和端口信息
    sockaddr_in local{};
    socklen_t localLen = sizeof(local);
    if (::getsockname(sockfd, reinterpret_cast<sockaddr*>(&local), &localLen) < 0) {
        LOG_ERROR("sockets::getLocalAddr");
    }
    InetAddress localAddr(local);

    //创建TcpConnection对象
    TcpConnectionPtr conn = std::make_shared<TcpConnection>(ioloop,
                                                            connName,
                                                            sockfd,
                                                            localAddr,
                                                            peerAddr);

    connections_[connName] = conn;
    // 下面的回调都是用户设置给TcpServer => TcpConnection的，至于Channel绑定的则是TcpConnection设置的四个，handleRead,handleWrite... 这下面的回调用于handlexxx函数中
    conn->setConnectionCallback(connectionCallback_);
    conn->setMessageCallback(messageCallback_);
    conn->setWriteCallback(writeCompleteCallback_);
    conn->setCloseCallback([this](const TcpConnectionPtr &conn){
        this->removeConnection(conn);
    });

    //将TcpConnection的建立连接函数投递到其对应poller的任务队列中
    ioloop->runInLoop([conn]() {
        conn->connectEstablished();
    });
}

//为了避免跨线程访问connection_，以及为了不加锁，通过removeConnectionInLoop将所有对connections_的操作都串行化到主线程
void TcpServer::removeConnection(const TcpConnectionPtr& conn)
{
    loop_->runInLoop([this, conn]() {
        this->removeConnectionInLoop(conn);
    });
}

void TcpServer::removeConnectionInLoop(const TcpConnectionPtr& conn)
{
    LOG_INFO("TcpServer::removeConnectionInLoop [%s] - connection %s\n",
             name_.c_str(), conn->name().c_str());
    connections_.erase(conn->name());
    EventLoop *ioLoop = conn->getLoop();
    ioLoop->queueInLoop([conn]() {
        conn->connectDestroyed();
    });
}

// 设置底层subLoop的个数
void TcpServer::setThreadNum(int numThreads)
{
    threadPool_->setThreadNum(numThreads);
}

//开启服务器监听 =>  loop_.loop()
void TcpServer::start()
{
    if (started_++ == 0) {

        threadPool_->start(threadInitCallback_);
        //把绑定在主EventLoop上的acceptor对应的fd开启监听，并把读事件注册给epoll
        loop_->runInLoop([this]() {
            this->acceptor_->listen();
        });
    }
}