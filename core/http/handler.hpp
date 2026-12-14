#pragma once

#include "message.hpp"

#include <functional>
#include <memory>

class Eventloop;

namespace http
{

class ResponseWriter;

using CancelCallback = std::function<void()>;

// 一条请求的处理器。
//
// 返回空 CancelCallback：handler 必须在返回前完成响应（Write/Finish）。
// 返回非空 CancelCallback：表示还有异步工作在跑；客户端断开时会调用它。
// writer 是 shared_ptr，handler 可以持有到 Finish/Abort。
using Handler = std::function<CancelCallback(
    const Request &request,
    std::shared_ptr<ResponseWriter> writer,
    Eventloop *loop)>;

} // namespace http
