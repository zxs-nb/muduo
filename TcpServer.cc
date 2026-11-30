#include "TcpServer.h"
#include "Logger.h"

#include <memory>

EventLoop* CheckLoopNotNull(EventLoop* loop)
{
    if (loop == nullptr) {
        LOG_FATAL("%s:%s:%d loop is null!", __FILE__, __FUNCTION__, __LINE__);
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
                , nextConnId_(1)
{
    //当有新连接到来时，会执行该回调
    acceptor_->setNewConnectionCallback(std::bind(&TcpServer::newConnection, this,
                                                  std::placeholders::_1, std::placeholders::_2));
}

TcpServer::~TcpServer()
{

}

void TcpServer::newConnection(int sockfd, const InetAddress &peerAddr)
{

}

//设置底层subLoop的个数
void TcpServer::setThreadNum(int numThreads)
{
    threadPool_->setThreadNum(numThreads);
}

//开启服务器监听 =>  loop_.loop()
void TcpServer::start()
{
    if (threadPool_->started()) {
        LOG_DEBUG("%s:%s:%d threadPool_ had started!", __FILE__, __FUNCTION__, __LINE__);
        return;
    }
    threadPool_->start(threadInitCallback_);
    //开启监听
    loop_->runInLoop(std::bind(&Acceptor::listen, acceptor_.get()));
}