#pragma once
#include "noncopyable.h"

#include <vector>
#include <string>
#include <algorithm>

class Buffer : noncopyable
{
public:
    static const size_t kCheapPrepend = 8; //类在缓冲区头部预留的字节数
    static const size_t kInitialSize = 1024; //初始化申请的字节数

    explicit Buffer(size_t initialSize = kInitialSize)
        : buffer_(kCheapPrepend + initialSize)
        , readerIndex_(kCheapPrepend)
        , writerIndex_(kCheapPrepend)
    {}

    //返回可读字节数
    size_t readableBytes() const
    {
        return writerIndex_ - readerIndex_;
    }

    //返回可写字节数
    size_t writableBytes() const
    {
        return buffer_.size() - writerIndex_;
    }

    //返回前向空闲空间的字节数
    size_t prependableBytes() const
    {
        return readerIndex_;
    }

    //返回缓冲区可读数据的起始地址
    const char* peek() const
    {
        return begin() + readerIndex_;
    }

    //用于取走已经读取或处理完毕的数据，更新缓冲区的可读区域
    void retrieve(size_t len)
    {
        //未取完数据
        if (len < readableBytes()) {
            readerIndex_ += len;
        }
        //len = readableBytes()取完数据，直接更新到头部
        else {
            retrieveAll();
        }
    }

    //可读区已空，直接更新到头部
    void retrieveAll()
    {
        readerIndex_ = kCheapPrepend;
        writerIndex_ = kCheapPrepend;
    }

    //把onMessage函数上报的Buffer数据，转为string类型的数据返回
    std::string retrieveAsString(size_t len)
    {
        std::string result(peek(), len);
        retrieve(len);
        return result;
    }
    std::string retrieveAllAsString() 
    {
        return retrieveAsString(readableBytes());
    }

    //保证可写空间足够，如果不够的话就扩容或者前移空间
    void ensureWritableBytes(size_t len) 
    {
        if (writableBytes() < len)
        {
            makeSpace(len);//进行扩容
        }
    } 

    //把[data, data+len)内存上的数据添加到writable缓冲区中
    void append(const char* data, size_t len)
    {
        ensureWritableBytes(len);
        std::copy(data, data + len, beginWrite());
        writerIndex_ += len;
    }

    //读函数，调用read将内核缓冲区的数据读到Buffer缓冲区中
    ssize_t readFd(int fd, int *saveErrno);
    //写函数，调用write将Buffer中的数据写到内核缓冲区中
    ssize_t writeFd(int fd, int *saveErrno);
    
    // 返回可读位置的指针
    char* beginWrite() 
    {
        return begin() + writerIndex_;
    }
    const char* beginWrite() const
    {
        return begin() + writerIndex_;
    }
private:
    //返回底层数组的首地址
    char *begin() { return buffer_.data(); }
    const char *begin() const { return buffer_.data(); }

    //可写空间不够，进行扩容，对比总共空闲空间，如果前移还不够就扩容
    void makeSpace(size_t len)
    {
        //len的长度大于可写空间+前向空闲空间
        if (writableBytes() + prependableBytes() < len + kCheapPrepend)
        {
            buffer_.resize(len + writerIndex_);
        }
        else  //说明前移多出的空间足够使用
        {
            size_t readable = readableBytes(); //记录可读字节数
            std::copy(begin() + readerIndex_,
                      begin() + writerIndex_,
                      begin() + kCheapPrepend);
            readerIndex_ = kCheapPrepend;
            writerIndex_ = kCheapPrepend + readable;
        }
    }

    std::vector<char> buffer_;
    size_t readerIndex_;
    size_t writerIndex_;
};