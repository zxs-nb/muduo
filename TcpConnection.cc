#include "TcpConnection.h"
#include "Logger.h"
#include "Socket.h"
#include "Channel.h"
#include "EventLoop.h"

#include <unistd.h>
#include <errno.h>

static EventLoop *CheckLoopNotNull(EventLoop *loop)
{
    if (loop == nullptr)
    {
        LOG_FATAL("%s:%s:%d TcpConnection loop is null!\n", __FILE__, __FUNCTION__, __LINE__);
    }
    return loop;
}

TcpConnection::TcpConnection(EventLoop *loop,
                             const std::string &name,
                             int sockfd,
                             const InetAddress &localAddr,
                             const InetAddress &peerAddr)
    : loop_(CheckLoopNotNull(loop)), name_(name), state_(kConnecting), reading_(true), sockfd_(std::make_unique<Socket>(sockfd)), channel_(std::make_unique<Channel>(loop, sockfd)), localAddr_(localAddr), peerAddr_(peerAddr), highWaterMark_(64 * 1024 * 1024) // 64M
{
    // 下面给channel_设置对应的回调函数，poller给channel通知感兴趣的事件发生了，channel会回调相应的操作函数
    channel_->setReadCallback([this](Timestamp receiveTime)
                              { this->handleRead(receiveTime); });
    channel_->setWriteCallback([this]()
                               { this->handleWrite(); });
    channel_->setCloseCallback([this]()
                               { this->handleClose(); });
    channel_->setErrorCallback([this]()
                               { this->handleError(); });
    LOG_INFO("TcpConnection::ctor[%s] at fd=%d", name_.c_str(), sockfd);
    sockfd_->setKeepAlive(true);
}

TcpConnection::~TcpConnection()
{
    LOG_INFO("TcpConnection::dtor[%s] at fd=%d state=%d \n",
             name_.c_str(), channel_->fd(), static_cast<int>(state_));
}

void TcpConnection::send(const std::string &buf)
{
    if (state_ == kConnected)
    {
        if (loop_->isInLoopThread())
        {
            sendInLoop(buf.c_str(), buf.size());
        }
        else
        {
            loop_->runInLoop([conn = shared_from_this(), buf]()
                             { conn->sendInLoop(buf.c_str(), buf.size()); });
        }
    }
}

// 发送数据，应用写得快，而内核发送数据慢，需要将待发送数据写入缓冲区，并且设置了水位回调
void TcpConnection::sendInLoop(const void *data, size_t len)
{
    ssize_t nwrote = 0;
    size_t remaining = len;
    bool faultError = false;
    if (state_ == kDisconnected)
    {
        return;
    }
    // channel不关注写事件且写缓冲区没有积压数据，说明可直接发送
    if (!channel_->isWriteEvent() && outputBuffer_.readableBytes() == 0)
    {
        nwrote = ::write(channel_->fd(), static_cast<const char*>(data), len);
        if (nwrote >= 0)
        { // 成功发送
            remaining = len - nwrote;
            if (remaining == 0 && writeCompleteCallback_)
            { // 发送完了，不用设置EPOLLOUT事件
                loop_->queueInLoop([cb = writeCompleteCallback_,
                                    conn = shared_from_this()]()
                                   {
                                    {
                                        cb(conn);
                                    } });
            }
        }
        else
        {
            nwrote = 0; // 更新已写的字节数，方便后面统一处理
            if (errno != EWOULDBLOCK && errno != EAGAIN)
            {
                LOG_ERROR("TcpConnection::sendInLoop");
                if (errno == EPIPE || errno == ECONNRESET)
                {
                    faultError = true;
                }
            }
        }
    }

    // 统一处理剩余未发送的数据
    if (!faultError && remaining > 0)
    { // 说明当前此次未将数据全部发送出去，剩余数据需要保存到缓冲区中，
        // 然后给channel注册EPOLLOUT事件，poller发现发送缓冲区有空间，就会通知对应的sock-channel，调用writeCallback回调
        size_t oldLen = outputBuffer_.readableBytes();
        // 积压数据>设置的水位线，且之前buffer中的数据未触发(保证了只有积压量从“低于水位”变成“达到或超过水位”的那一次才会告警。)
        // 且上层用户设置了高水位回调，则触发水位线回调
        if (oldLen + remaining >= highWaterMark_ && oldLen < highWaterMark_ && highWaterMarkCallback_)
        {
            loop_->queueInLoop([cb = highWaterMarkCallback_, // 保证异步执行，防止修改当前连接状态，破坏当前执行逻辑
                                conn = shared_from_this(),
                                len = oldLen + remaining]()
                               { cb(conn, len); });
        }

        outputBuffer_.append(static_cast<const char *>(data) + nwrote, remaining);

        // 如果channel还是未关注写事件，就新增写事件
        if (!channel_->isWriteEvent())
        {
            channel_->enableWriting();
        }
    }
}

// 关闭连接
void TcpConnection::shutdown()
{
    if (state_ == kConnected)
    {
        setState(kDisconnecting);
        loop_->runInLoop([conn = shared_from_this()]()
                         { conn->shutdownInLoop(); });
    }
}

void TcpConnection::shutdownInLoop()
{
    if (!channel_->isWriteEvent()) {  //说明outputBuffer_中数据已经全部发送完成
        sockfd_->shutdownWrite();  //关闭写端       
    }
}

// 连接建立
void TcpConnection::connectEstablished()
{
    setState(kConnected);
    channel_->tie(shared_from_this());
    channel_->enableReading();

    // 新连接建立，调用上层客户传递的回调
    connectionCallback_(shared_from_this());
}

// 连接销毁
void TcpConnection::connectDestroyed()
{
    if (state_ == kConnected)
    {
        setState(kDisconnected);
        channel_->disableAll();                  // 从epoll关注中删除
        connectionCallback_(shared_from_this()); // 连接断开，调用上层客户传递的回调
    }
    channel_->remove(); // 从列表中删除
}

// 读是相对服务器而言的 当对端客户端有数据到达 服务器端检测到EPOLLIN 就会触发该fd上的回调 handleRead取读走对端发来的数据
void TcpConnection::handleRead(Timestamp receiveTime)
{
    int savedErrno = 0; // 有数据到达
    ssize_t n = inputBuffer_.readFd(channel_->fd(), &savedErrno);
    if (n > 0)
    {
        // 已建立连接的用户有可读事件发生了 调用用户传入的回调操作onMessage shared_from_this就是获取了TcpConnection的智能指针
        messageCallback_(shared_from_this(), &inputBuffer_, receiveTime);
    }
    else if (n == 0)
    { // 客户断开
        handleClose();
    }
    else
    { // 出错了
        errno = savedErrno;
        LOG_ERROR("TcpConnection::handleRead errno=%d\n", errno);
        handleError();
    }
}

void TcpConnection::handleWrite()
{
    if (channel_->isWriteEvent())
    {
        int savedErrno = 0;
        ssize_t n = outputBuffer_.writeFd(channel_->fd(), &savedErrno);
        if (n > 0)
        {
            outputBuffer_.retrieve(n); // 从缓冲区读取reable区域的数据移动readindex下标
            if (outputBuffer_.readableBytes() == 0)
            {
                channel_->disableWriting();
            }
            if (writeCompleteCallback_)
            {
                // TcpConnection对象在其所在的subloop中 向pendingFunctors_中加入回调
                loop_->queueInLoop([cb = writeCompleteCallback_, conn = shared_from_this()]()
                                   { cb(conn); });
            }
            if (state_ == kDisconnecting)
            {
                shutdownInLoop(); // 发送数据全部发送完成后，通常通过 shutdown(fd, SHUT_WR) 关闭 socket 的写端，实现 TCP 半关闭。
            }
            // 若 outputBuffer_.readableBytes() > 0，什么都不用做：
            // 保持 EPOLLOUT 开启，等下一轮内核腾出空间后再次触发 handleWrite()
        }
        else
        {
            LOG_ERROR("TcpConnection::handleWrite errno=%d\n", savedErrno);
        }
    }
    else
    {
        // 防御性日志：同一次 epoll_wait 中前面的回调（如 handleClose）可能已经关闭了写事件
        LOG_ERROR("TcpConnection fd=%d is down, no more writing \n", channel_->fd());
    }
}

//底层Channel通过poller通知调用回调，poller=> channel::closeCallback => TcpConnection::handleClose
void TcpConnection::handleClose()
{
    LOG_INFO("TcpConnection::handleClose() fd=%d state=%d", channel_->fd(), static_cast<int>(state_));
    setState(kDisconnected);
    channel_->disableAll();
    TcpConnectionPtr conn(shared_from_this());
    connectionCallback_(conn); // 连接回调
    closeCallback_(conn);      // 执行关闭连接的回调 执行的是TcpServer::removeConnection回调方法   // must be the last line
}

/*
int getsockopt (int __fd, int __level, int __optname,
               void *__restrict __optval,
               socklen_t *__restrict __optlen)
*/

void TcpConnection::handleError()
{
    int optval;
    socklen_t optlen = sizeof(optval);
    int err = 0;
    if (::getsockopt(channel_->fd(), SOL_SOCKET, SO_ERROR, &optval, &optlen) < 0)
    {
        err = errno;
    }
    else
    {
        err = optval;
    }
    LOG_ERROR("TcpConnection::handleError name:%s - SO_ERROR:%d\n", name_.c_str(), err);
}