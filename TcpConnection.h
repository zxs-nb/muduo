#pragma once
#include "noncopyable.h"
#include "InetAddress.h"
#include "Buffer.h"
#include "Callbacks.h"
#include "Timestamp.h"

#include <atomic>
#include <memory>
#include <string>

class EventLoop;
class Socket;
class Channel;

class TcpConnection : noncopyable, public std::enable_shared_from_this<TcpConnection>
{
public:
    TcpConnection(EventLoop* loop,
                const std::string& name,
                int sockfd,
                const InetAddress& localAddr,
                const InetAddress& peerAddr);
    ~TcpConnection();

    EventLoop *getLoop() const { return loop_; }
    const std::string &name() const { return name_; }
    const InetAddress &localAddress() const { return localAddr_; }
    const InetAddress &peerAddress() const { return peerAddr_; }

    //判断是否已建立连接
    bool connected() const { return state_ == kConnected; }
    
    //发送数据
    void send(const std::string& buf);
    void sendFile(int fileDescriptor, off_t offset, size_t count); 

    //关闭半连接
    void shutdown();

    void setConnectionCallback(ConnectionCallback cb) { connectionCallback_ = std::move(cb); }
    void setMessageCallback(MessageCallback cb) { messageCallback_ = std::move(cb); }
    void setWriteCallback(WriteCompleteCallback cb) { writeCompleteCallback_ = std::move(cb); }
    void setCloseCallback(CloseCallback cb) { closeCallback_ = std::move(cb); }
    void setHighWaterMarkCallback(HighWaterMarkCallback cb) { highWaterMarkCallback_ = std::move(cb); }

    // 连接建立
    void connectEstablished();
    // 连接销毁
    void connectDestroyed();
private:
    enum StateE
    {   
        kDisconnected, //已断开（终态）
        kConnecting,   //正在建立（初态）
        kConnected,    //已建立，正常通信中
        kDisconnecting //正在优雅半关闭（等待发完剩余数据）
    };
    void setState(StateE state) { state_ = state; }

    //注册给Channel使用的回调
    void handleRead(Timestamp receiveTime); //调用buffer的读操作，以及用户注册的消息回调
    void handleWrite();                     //调用Buffer的写操作，以及用户注册的处理完全的写回调
    void handleClose();                     //
    void handleError();                     //


    void sendInLoop(const void *data, size_t len);
    void shutdownInLoop();
    void sendFileInLoop(int fileDescriptor, off_t offset, size_t count);

    // 这里是baseloop还是subloop由TcpServer中创建的线程数决定 
    //若为多Reactor 该loop_指向subloop 若为单Reactor 该loop_指向baseloop
    EventLoop *loop_; 
    const std::string name_;
    std::atomic_int state_; //记录当前状态(kDisconnected...)
    bool reading_;          //连接是否在监听读事件

    std::unique_ptr<Socket> sockfd_;  //管理socket的fd
    std::unique_ptr<Channel> channel_; //fd绑定的通道Channel
   
    const InetAddress localAddr_; // 记录本地通信地址
    const InetAddress peerAddr_; //记录对端地址

    // 这些回调TcpServer也有 用户通过写入TcpServer注册 
    // TcpServer再将注册的回调传递给TcpConnection TcpConnection再将回调注册到Channel中
    ConnectionCallback connectionCallback_; //连接建立和断开回调
    CloseCallback closeCallback_;           //关闭连接的回调
    MessageCallback messageCallback_;       //收到消息的回调
    WriteCompleteCallback writeCompleteCallback_; //发送完消息的回调
    HighWaterMarkCallback highWaterMarkCallback_; //高水位回调
    size_t highWaterMark_; // 高水位阈值

    //数据缓冲区
    Buffer inputBuffer_;  // 接收消息的缓冲区
    Buffer outputBuffer_; // 发送消息的缓冲区  用户调用send向outputBuffer_发
};