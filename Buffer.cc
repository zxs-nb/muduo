#include "Buffer.h"

#include <errno.h>
#include <sys/uio.h>
#include <unistd.h>

//从fd上读取数据，Poller工作在LT模式
//Buffer缓冲区是有大小的，但是从fd上读数据时，并不知道tcp数据的最终大小
ssize_t Buffer::readFd(int fd, int *saveErrno)
{
    char extraBuf[65536];
    iovec vec[2];
    const size_t writable = writableBytes();
    vec[0].iov_base = beginWrite();
    vec[0].iov_len = writable;

    vec[1].iov_base = extraBuf;
    vec[1].iov_len = sizeof(extraBuf);

    const int iovcnt = (writable < sizeof(extraBuf)) ? 2 : 1;
    const ssize_t n = ::readv(fd, vec, iovcnt);
    if (n < 0) {
        *saveErrno = errno;
    }
    else if (n <= writable) {  //buffer_的可写缓冲区已经足够读写
        writerIndex_ += n;
    }
    else {  //extraBuf中也写入了数据
        writerIndex_ = buffer_.size();
        append(extraBuf, n - writable);
    }
    return n;
}

//发送数据，一次性
ssize_t Buffer::writeFd(int fd, int *saveErrno)
{
    ssize_t n = ::write(fd, peek(), readableBytes());
    if (n < 0) {
        *saveErrno = errno;
    }
    return n;
}